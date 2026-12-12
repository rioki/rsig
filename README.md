# rioki's signal library

rsig is a small, header-only C++20 signal/slot library. It provides thread-safe
observer registration, automatic disconnection and customizable dispatch.

## Getting Started

Create a signal with the argument types you want to pass to its observers,
connect functions to it and emit the signal whenever necessary.

```cpp
#include <rsig/rsig.h>
#include <iostream>

int main()
{
    auto processing_signal = rsig::signal<unsigned int, unsigned int>{};

    processing_signal.connect([](auto done, auto total) {
        auto percent = static_cast<float>(done) / total * 100.0f;
        std::cout << "Handled " << done << " of " << total
                  << " [" << percent << "%]\n";
    });

    processing_signal.emit(1u, 10u);
}
```

A signal without arguments is declared as `rsig::signal<>`. You can connect
any number of observers, including functions, lambdas and callable objects.
By default, observers are called synchronously on the emitting thread, in
connection order.

### Observer Count

For `rsig::signal<Args...>`, the return value of `emit()` is the number of
observers registered when the emission snapshot was taken. This is useful when an event needs a default
action if nobody is listening:

```cpp
if (quit_handlers.emit() == 0u)
{
    stop();
}
```

This avoids a race between checking for observers and emitting the signal.
Custom dispatchers define their own return type and semantics.

## Lifetime

A connection is an opaque handle to an observer registration. Keep the handle
if you need to disconnect the observer later.

```cpp
auto moved = rsig::signal<int, int>{};

auto con = moved.connect([](int x, int y) {
    // Handle mouse movement.
});

moved.emit(100, 200);
con.disconnect();
```

Destroying a connection handle does not disconnect its observer. A connection
can outlive its signal without keeping the signal alive.

### Automatic Disconnection

Use `rsig::slot` to manage a connection through RAII:

```cpp
class PlayerController
{
public:
    void activate(rsig::signal<int, int>& moved)
    {
        move_slot = moved.connect([this](auto x, auto y) {
            control(x, y);
        });
    }

    void deactivate()
    {
        move_slot.disconnect();
    }

private:
    void control(int x, int y)
    {
        // magic and unicorns
    }

    rsig::slot move_slot;
};
```

The slot disconnects automatically when destroyed or replaced. It may also
outlive the signal. Explicit disconnection is possible when needed.

Disconnection removes the observer from future emission snapshots. It does
not wait for running observers or cancel pending invocations. In the example
above, the caller must ensure that no outstanding invocation accesses the
controller after its lifetime ends. This matters whenever emissions overlap
with destruction, particularly with asynchronous dispatch.

### Receiver Shutdown

When a callback can overlap with receiver destruction, use `rsig::lifetime`
to wrap callbacks that access the receiver. One lifetime can guard callbacks
connected to several signals. The check runs when a dispatcher invokes the
wrapper, so it also applies to callbacks queued before shutdown.

```cpp
struct Receiver
{
    void on_move(int x, int y);
};

auto moved = rsig::signal<int, int>{};
auto lifetime = rsig::lifetime{};
auto controller = std::make_unique<Receiver>();
auto move_slot = rsig::slot{moved.connect(lifetime.wrap(
    [receiver = controller.get()](int x, int y) {
        receiver->on_move(x, y);
    }
))};

// Before destroying the controller or tearing down its state:
lifetime.close();
move_slot.disconnect();
lifetime.wait();
controller.reset();
```

Closing is permanent and prevents further callbacks from entering. Waiting
covers calls admitted before closing, including calls that throw. Call
`wait()` from a context that lets those callbacks finish. Destroying the
lifetime object closes it without waiting. Work launched by a callback needs
its own lifetime protection.

For a receiver already owned by a `shared_ptr`, use `rsig::weak_bind` to hold
it alive for the duration of a call. A callback whose receiver has expired
is skipped.

```cpp
auto controller = std::make_shared<Receiver>();
auto move_slot = rsig::slot{moved.connect(
    rsig::weak_bind(std::weak_ptr{controller}, &Receiver::on_move)
)};
```

## Emission Semantics

Each emission takes a snapshot of the registered observers before dispatch.
The snapshot shares ownership of callable objects rather than copying them.

- Observers can connect or disconnect themselves or other observers during emission.
- Changes to registrations affect subsequent snapshots, not the current snapshot.
- Recursive emission is supported; each emission takes its own snapshot.
- Mutable callable state persists between emissions.
- Move-only callable objects and lambda captures are supported.

For example, an observer can own a unique pointer:

```cpp
auto sig = rsig::signal<int>{};

sig.connect([count = std::make_unique<int>(0)](int value) {
    *count += value;
});

sig.emit(1);
sig.emit(2);
```

Value arguments are copied for each observer by the default dispatcher.
Reference arguments retain their reference semantics. Move-only value
arguments and rvalue-reference arguments are not supported by the default
multicast dispatcher.

Exceptions thrown by observers propagate to the caller with the default
dispatcher and interrupt the current emission. Custom dispatchers define their
own exception handling semantics.

## Thread Safety

Signal bookkeeping is thread safe. Multiple threads may connect, disconnect and
emit on the same signal, provided the signal remains alive and is not moved
concurrently.

The internal mutex protects observer registration and snapshot creation. It is
not held while observers are invoked. Even with the default serial dispatcher,
concurrent emissions may invoke the same observer concurrently.

Synchronization of observer state, referenced arguments and captured objects
is the responsibility of the caller. Connection and slot handles themselves
must not be concurrently modified without synchronization.

## Custom Dispatchers

The default signal is an alias for a policy-based signal:

```cpp
template <typename... Args>
using signal = basic_signal<serial_dispatch, Args...>;
```

A dispatcher is a class template parameterized by the signal's argument types.
Its call operator receives the snapshot as a vector of
`rsig::observer<Args...>` objects followed by the emitted arguments.
It must be callable on a const dispatcher object.

The return value of the dispatcher becomes the return value of `emit()`.
The default `serial_dispatch` returns `size_t`, preserving the observer count
contract of `rsig::signal`. A fire-and-forget dispatcher can return `void`,
while a completion-aware dispatcher can return a `std::future<void>` or a
scheduler-specific completion handle. rsig does not impose a common result type.

For example, an asynchronous signal can be implemented using the application's
existing scheduling infrastructure. The dispatcher receives a scheduler
instance through its constructor:

```cpp
// Provided by your application's scheduling infrastructure.
class scheduler
{
public:
    void schedule(std::function<void()> task);
};

template <typename... Args>
class async_dispatch
{
public:
    explicit async_dispatch(scheduler& sched)
        : sched(sched)
    {}

    void operator()(std::vector<rsig::observer<Args...>> tasks,
                    Args... args) const
    {
        for (auto& task : tasks)
        {
            sched.schedule([task = std::move(task), ...args = args] {
                task(args...);
            });
        }
    }

private:
    scheduler& sched;
};

template <typename... Args>
using async_signal = rsig::basic_signal<async_dispatch, Args...>;
```

The resulting signal uses the same connection and emission interface as a
regular signal, with the dispatcher instance supplied at construction.
Since this dispatcher returns `void`, so does `emit()`:

```cpp
auto sched = scheduler{};
auto changed = async_signal<int>{async_dispatch<int>{sched}};

changed.connect([](int value) {
    // Executed asynchronously.
});

changed.emit(42);
```

Assuming `scheduler::schedule()` enqueues work without waiting for completion,
this is fire-and-forget dispatch. Each observer is scheduled independently
and may execute concurrently. The scheduled tasks own their observer handles
and copies of the emitted arguments.

The scheduler must remain alive while the signal uses it. Its implementation
is outside the scope of this example. This example copies arguments into each
scheduled task and is intended for copyable value arguments.

### Tracking Completion

A dispatcher can instead return a completion object representing the entire
emission. For example, a dispatcher returning `std::future<void>` could be
used as follows:

```cpp
auto completion = changed.emit(42);
completion.get();
```

This assumes `changed` uses a completion-aware dispatcher, rather than the
fire-and-forget dispatcher above. Such a dispatcher is responsible for making
the completion object ready when all invocations belonging to the emission
have finished, including defining how failures are reported.

Completion belongs to the emission, not the connection. Disconnecting an
observer does not cancel or wait for outstanding invocations. Before destroying
objects referenced by observers, callers must synchronize all relevant
outstanding emissions or otherwise ensure the objects remain alive.

## Integration

rsig requires a C++20 compiler and standard library. Include `<rsig/rsig.h>`
to use the library.

For an installed CMake package:

```cmake
find_package(rsig CONFIG REQUIRED)
target_link_libraries(my_target PRIVATE rsig::rsig)
```

Alternatively, add the source directory to your CMake project:

```cmake
add_subdirectory(rsig)
target_link_libraries(my_target PRIVATE rsig::rsig)
```

The CMake build requires CMake 4.2 or newer. GoogleTest is required only when
building tests; set `BUILD_TESTING=OFF` to disable them.

## License

rsig is distributed under the [MIT License](LICENSE.txt).
