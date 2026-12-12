// rsig - rioki's signal library
// Copyright (c) 2020-2026 Sean Farrell
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#pragma once

#include <cassert>

#include <concepts>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace rsig
{
    using connection_id = size_t;

    //! Shared handle to a callable, including move-only callables.
    //!
    //! Copies share the same callable and its state. Concurrent invocations
    //! require appropriate synchronization by the caller.
    template <typename... Args>
    class observer
    {
        struct basic_handler
        {
            virtual ~basic_handler() = default;
            virtual void invoke(Args&&... args) = 0;
        };

        template <typename F>
        struct handler : basic_handler
        {
            F fun;

            template <typename T>
            explicit handler(T&& fun)
            : fun(std::forward<T>(fun)) {}

            void invoke(Args&&... args) override
            {
                std::invoke(fun, std::forward<Args>(args)...);
            }
        };

        template <typename F>
        static bool is_empty(const F& fun)
        {
            if constexpr (std::is_pointer_v<F> || std::is_member_pointer_v<F>)
                return fun == nullptr;
            else
                return false;
        }

        template <typename Signature>
        static bool is_empty(const std::function<Signature>& fun)
        {
            return !fun;
        }

#if defined(__cpp_lib_move_only_function)
        template <typename Signature>
        static bool is_empty(const std::move_only_function<Signature>& fun)
        {
            return !fun;
        }
#endif

    public:
        observer() = default;
        observer(std::nullptr_t) noexcept {}

        template <typename F>
            requires (!std::same_as<std::remove_cvref_t<F>, observer> &&
                      std::is_constructible_v<std::decay_t<F>, F> &&
                      std::is_invocable_r_v<void, std::decay_t<F>&, Args...>)
        observer(F&& fun)
        {
            if (!is_empty(fun))
            {
                impl = std::make_shared<handler<std::decay_t<F>>>(std::forward<F>(fun));
            }
        }

        explicit operator bool () const noexcept
        {
            return static_cast<bool>(impl);
        }

        void operator () (Args... args) const
        {
            assert(impl);
            impl->invoke(std::forward<Args>(args)...);
        }

    private:
        std::shared_ptr<basic_handler> impl;
    };

    //! Synchronously invokes observers in connection order on the emitting thread.
    //!
    //! Value arguments are copied for each observer; reference arguments retain
    //! their reference semantics. Move-only value and rvalue-reference arguments
    //! are not supported. Exceptions propagate and interrupt the emission.
    //! Returns the snapshot size on successful completion. Concurrent emissions
    //! are not serialized with respect to one another.
    template <typename... Args>
    struct serial_dispatch
    {
        size_t operator () (const std::vector<observer<Args...>>& tasks, Args... args) const
        {
            for (const auto& task : tasks)
            {
                assert(task);
                task(args...);
            }
            return tasks.size();
        }
    };

    struct basic_signal_state
    {
        virtual ~basic_signal_state() = default;
        virtual void disconnect(connection_id id) = 0;
    };

    template <
        template <typename...> typename Dispatcher,
        typename... Args
    >
    struct signal_state : basic_signal_state
    {
        using fun_t = observer<Args...>;

        mutable std::mutex                              mutex;
        connection_id                                   last_id = 0;
        std::map<size_t, observer<Args...>>             observers;
        [[no_unique_address]] Dispatcher<Args...>       dispatch;

        explicit signal_state(Dispatcher<Args...> dispatch = {})
        : dispatch(std::move(dispatch)) {}

        connection_id connect(fun_t fun)
        {
            if (!fun)
            {
                throw std::invalid_argument("Signal observer is invalid.");
            }

            auto lk = std::lock_guard(mutex);
            auto id = ++last_id;
            observers.emplace(id, std::move(fun));
            return id;
        }

        void disconnect(connection_id id) override
        {
            auto node = [&] {
                auto lk = std::lock_guard(mutex);
                return observers.extract(id);
            }();

            if (node.empty())
            {
                throw std::runtime_error("Invalid connection id.");
            }
        }

        auto snapshot() const
        {
            auto lk = std::lock_guard(mutex);

            auto result = std::vector<observer<Args...>>{};
            result.reserve(observers.size());

            for (const auto& [id, fun] : observers)
            {
                result.push_back(fun);
            }

            return result;
        }

        decltype(auto) emit(Args... args) const
        {
            return dispatch(snapshot(), std::forward<Args>(args)...);
        }
    };

    //! Handle to a signal / observer connection.
    //!
    //! Destroying a handle does not disconnect the observer or keep the signal alive.
    //! Copies refer to the same registration; disconnect it only once.
    //!
    //! @note The connection struct is to be considered opaque to the user.
    struct connection
    {
        connection_id                     id = 0u;
        std::weak_ptr<basic_signal_state> wstate;

        //! Remove the observer from future emission snapshots and clear this handle.
        //!
        //! An empty handle or expired signal requires no action. Existing snapshots
        //! are unaffected; this operation neither waits for nor cancels invocations.
        //! @pre If the signal still exists, a nonempty handle must refer to an active registration.
        void disconnect()
        {
            if (auto state = wstate.lock())
            {
                state->disconnect(id);
                wstate = {};
                id     = 0u;
            }
        }
    };

    //! A signal multiplexer with a customizable dispatch policy.
    //!
    //! Each emission takes a snapshot of registered observers and releases the
    //! registration mutex before dispatch. Registration changes affect future
    //! snapshots only. Recursive emission and registration changes during emission
    //! are supported.
    //!
    //! @note Registration and snapshot creation are thread safe while the signal
    //! remains alive and is not moved. The dispatcher controls execution and
    //! completion. Concurrent emissions may invoke the same observer concurrently;
    //! synchronization of dispatcher state, observer state and referenced objects
    //! is the caller's responsibility.
    template <
        template <typename...> typename Dispatcher,
        typename... Args
    >
    class basic_signal
    {
    public:
        using fun_t = observer<Args...>;

        //! Constructor
        basic_signal()
        : state(std::make_shared<signal_state<Dispatcher, Args...>>()) {}

        //! Construct a signal with the supplied dispatcher instance.
        basic_signal(Dispatcher<Args...> dispatch)
        : state(std::make_shared<signal_state<Dispatcher, Args...>>(std::move(dispatch))) {}

        //! Move Constructor
        basic_signal(basic_signal&& other) noexcept
        : state(std::move(other.state)) {}

        //! Destructor
        ~basic_signal() = default;

        //! Move Assignment
        basic_signal& operator = (basic_signal&& other) noexcept
        {
            if (this != &other)
            {
                state    = std::move(other.state);
            }
            return *this;
        }

        //! Connect an observer to the signal.
        //!
        //! @param fun the callable to register, including move-only callables
        //! @return the connection for this observer
        //! @throws std::invalid_argument if the observer is empty
        //!
        //! @warning Disconnect before destroying objects referenced by the observer
        //! and ensure all relevant outstanding invocations have completed.
        connection connect(fun_t fun)
        {
            assert(state);
            return connection{
                .id     = state->connect(std::move(fun)),
                .wstate = state
            };
        }

        //! Remove an observer from future emission snapshots.
        //!
        //! Existing snapshots are unaffected. This does not wait for or cancel
        //! outstanding invocations, nor does it clear the caller's connection handle.
        //! @param con the connection returned by connect
        //! @pre con must identify an active registration in this signal.
        void disconnect(connection con)
        {
            assert(state);
            state->disconnect(con.id);
        }

        //! Emit a signal.
        //!
        //! Passes the observer snapshot and arguments to the dispatcher. The
        //! dispatcher must be callable on a const object and must retain any
        //! observer handles and arguments needed after dispatch returns.
        //!
        //! @param args the values of this signal event
        //! @return the dispatcher's result, including void if applicable
        //! @note Execution, completion and exception semantics are dispatcher-specific.
        decltype(auto) emit(Args... args) const
        {
            assert(state);
            return state->emit(std::forward<Args>(args)...);
        }

    private:
        std::shared_ptr<signal_state<Dispatcher, Args...>> state;

        basic_signal(const basic_signal&) = delete;
        basic_signal& operator = (const basic_signal&) = delete;
    };

    //! Signal using the default synchronous multicast dispatcher.
    template <typename... Args>
    using signal = basic_signal<serial_dispatch, Args...>;

    //! RAII helper for automatic disconnection.
    //!
    //! A slot disconnects its registration when destroyed or replaced, if the
    //! signal still exists. Do not disconnect the registration through another
    //! handle while the slot manages it.
    //!
    //! Disconnection does not synchronize with outstanding invocations. The caller
    //! must ensure referenced objects remain alive until those invocations complete.
    class slot
    {
    public:
        //! Create empty slot.
        slot() = default;

        //! Take responsibility for disconnecting a registration.
        slot(rsig::connection conn)
        : conn(std::move(conn)) {}

        //! Move a slot.
        slot(slot&& other) noexcept
        : conn(std::exchange(other.conn, {})) {}

        //! Automatically disconnect from signal, if present and valid.
        ~slot()
        {
            disconnect();
        }

        //! Disconnect and move a slot.
        slot& operator=(slot&& other) noexcept
        {
            if (this != &other)
            {
                disconnect();
                conn = std::exchange(other.conn, {});
            }
            return *this;
        }

        //! Disconnect the managed registration from future emissions.
        //!
        //! An empty slot or expired signal requires no action. Existing snapshots
        //! are unaffected.
        //! @pre The managed registration must not have been disconnected elsewhere.
        void disconnect()
        {
            conn.disconnect();
        }

    private:
        rsig::connection conn;
    };

    //! Controls entry to a group of observer callbacks during receiver shutdown.
    //!
    //! Wrap each callback that uses the receiver. Before destroying the receiver,
    //! close this lifetime, disconnect its slots and wait for admitted callbacks.
    //! Callbacks in existing snapshots can still run their wrappers and will skip
    //! the underlying callable if they have not entered before close().
    class lifetime
    {
        struct state
        {
            std::mutex mutex;
            std::condition_variable drained;
            size_t active = 0;
            bool closed = false;

            bool try_enter()
            {
                auto lk = std::lock_guard(mutex);
                if (closed)
                {
                    return false;
                }
                ++active;
                return true;
            }

            void leave()
            {
                auto lk = std::lock_guard(mutex);
                if (--active == 0 && closed)
                {
                    drained.notify_all();
                }
            }
        };

        struct invocation
        {
            state& shared;

            ~invocation()
            {
                shared.leave();
            }
        };

    public:
        lifetime() = default;
        lifetime(const lifetime&) = delete;
        lifetime& operator=(const lifetime&) = delete;

        //! Close the lifetime without waiting for callbacks.
        ~lifetime()
        {
            close();
        }

        //! Permanently prevent further callbacks from entering. May be called
        //! repeatedly, including from within a wrapped callback.
        void close()
        {
            auto lk = std::lock_guard(shared->mutex);
            shared->closed = true;
            if (shared->active == 0)
            {
                shared->drained.notify_all();
            }
        }

        //! Wait until the lifetime is closed and all admitted callbacks have
        //! returned or unwound. Call close() first for receiver shutdown.
        //! Do not wait from an admitted callback or block its progress.
        void wait() const
        {
            auto lk = std::unique_lock(shared->mutex);
            shared->drained.wait(lk, [this] {
                return shared->closed && shared->active == 0;
            });
        }

        //! Wrap a synchronous callable. Entry is checked when the wrapper runs.
        //! Concurrent calls still require synchronization of the callable and
        //! receiver. Work launched by the callable needs its own lifetime protection.
        template <typename F>
        auto wrap(F&& fun) const
        {
            return [shared = shared, fun = std::forward<F>(fun)]<typename... Args>(Args&&... args) mutable
                requires std::invocable<std::decay_t<F>&, Args...>
            {
                if (shared->try_enter())
                {
                    auto guard = invocation{*shared};
                    std::invoke(fun, std::forward<Args>(args)...);
                }
            };
        }

    private:
        std::shared_ptr<state> shared = std::make_shared<state>();
    };

    //! Bind a callable to a weak receiver. If the receiver still exists when
    //! invoked, keep it alive through the call and pass it as the first argument.
    template <typename T, typename F>
    auto weak_bind(std::weak_ptr<T> target, F&& fun)
    {
        return [target = std::move(target), fun = std::forward<F>(fun)]<typename... Args>(Args&&... args) mutable
            requires std::invocable<std::decay_t<F>&, T&, Args...>
        {
            if (auto receiver = target.lock())
            {
                std::invoke(fun, *receiver, std::forward<Args>(args)...);
            }
        };
    }

    template<typename Class, class Ret, class... Args>
    using method_pointer = Ret(Class::*)(Args...);

    template<typename Class, class Ret, class... Args>
    using method_pointer_const = Ret(Class::*)(Args...) const;

    template<typename Class, class Ret, class... Args>
    using method_pointer_ne = Ret(Class::*)(Args...) noexcept;

    template<typename Class, class Ret, class... Args>
    using method_pointer_const_ne = Ret(Class::*)(Args...) const noexcept;

    template <typename Class, typename Ret, typename... Args> [[deprecated]]
    std::function<Ret (Args...)> mem_fun(Class* that, method_pointer<Class, Ret, Args...> method)
    {
        return [that, method] (Args... args) {
            (that->*method)(args...);
        };
    }

    template <typename Class, typename Ret, typename... Args> [[deprecated]]
    std::function<Ret (Args...)> mem_fun(Class* that, method_pointer_const<Class, Ret, Args...> method)
    {
        return [that, method] (Args... args) {
            (that->*method)(args...);
        };
    }

    template <typename Class, typename Ret, typename... Args> [[deprecated]]
    std::function<Ret (Args...)> mem_fun(Class* that, method_pointer_ne<Class, Ret, Args...> method)
    {
        return [that, method] (Args... args) {
            (that->*method)(args...);
        };
    }

    template <typename Class, typename Ret, typename... Args> [[deprecated]]
    std::function<Ret (Args...)> mem_fun(Class* that, method_pointer_const_ne<Class, Ret, Args...> method)
    {
        return [that, method] (Args... args) {
            (that->*method)(args...);
        };
    }
}
