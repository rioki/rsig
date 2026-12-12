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

#include <rsig/rsig.h>

#include <chrono>
#include <future>
#include <latch>

#include <gtest/gtest.h>

template <typename... Args>
struct deferred_dispatch
{
    std::vector<std::function<void()>>* queue;

    size_t operator()(std::vector<rsig::observer<Args...>> tasks, Args... args) const
    {
        for (auto& task : tasks)
        {
            queue->push_back(std::bind(std::move(task), args...));
        }
        return tasks.size();
    }
};

TEST(dispatcher, deferred_dispatch)
{
    auto queue = std::vector<std::function<void()>>{};
    auto sig = rsig::basic_signal<deferred_dispatch, int>{{&queue}};
    auto value = 0;

    sig.connect([&](int v) { value = v; });

    auto count = sig.emit(42);

    EXPECT_EQ(count, 1u);
    EXPECT_EQ(value, 0);
    ASSERT_EQ(queue.size(), 1u);

    queue.front()();

    EXPECT_EQ(value, 42);
}

TEST(lifetime, skips_queued_callback_after_close)
{
    auto queue = std::vector<std::function<void()>>{};
    auto sig = rsig::basic_signal<deferred_dispatch, int>{{&queue}};
    auto target = std::make_unique<int>(0);
    {
        auto lifetime = rsig::lifetime{};
        auto slot = rsig::slot{sig.connect(lifetime.wrap(
            [&target, receiver = target.get(), offset = std::make_unique<int>(2)](int value) {
                ASSERT_EQ(target.get(), receiver);
                *receiver = value + *offset;
            }
        ))};

        sig.emit(40);
        sig.emit(99);
        ASSERT_EQ(queue.size(), 2u);
        queue[0]();
        EXPECT_EQ(*target, 42);

        lifetime.close();
        slot.disconnect();
        lifetime.wait();
        target.reset();
    }

    queue[1]();
}

TEST(lifetime, waits_for_admitted_callback_to_unwind)
{
    auto lifetime = rsig::lifetime{};
    auto sig = rsig::signal<>{};
    auto entered = std::latch{1};
    auto release = std::latch{1};

    sig.connect(lifetime.wrap([&] {
        entered.count_down();
        release.wait();
        throw std::runtime_error("observer failed");
    }));

    auto emission = std::async(std::launch::async, [&] { sig.emit(); });
    entered.wait();
    lifetime.close();

    auto start_wait = std::latch{1};
    auto completion = std::async(std::launch::async, [&] {
        start_wait.count_down();
        lifetime.wait();
    });
    start_wait.wait();
    EXPECT_EQ(completion.wait_for(std::chrono::milliseconds{20}),
              std::future_status::timeout);

    release.count_down();
    EXPECT_THROW(emission.get(), std::runtime_error);
    completion.get();
    EXPECT_EQ(sig.emit(), 1u);
}

TEST(lifetime, destructor_closes_wrappers)
{
    auto sig = rsig::signal<>{};
    {
        auto lifetime = rsig::lifetime{};
        sig.connect(lifetime.wrap([] { ADD_FAILURE() << "Closed lifetime admitted a call"; }));
    }

    EXPECT_EQ(sig.emit(), 1u);
}

TEST(dispatcher, weak_bind_keeps_receiver_alive_during_call)
{
    auto owner = std::make_shared<int>(42);
    auto weak = std::weak_ptr{owner};
    auto calls = 0;
    auto sig = rsig::signal<>{};
    sig.connect(rsig::weak_bind(weak, [&](int& value) {
        ++calls;
        owner.reset();
        EXPECT_EQ(value, 42);
        EXPECT_FALSE(weak.expired());
    }));

    EXPECT_EQ(sig.emit(), 1u);
    EXPECT_TRUE(weak.expired());
    EXPECT_EQ(sig.emit(), 1u);
    EXPECT_EQ(calls, 1);
}

TEST(dispatcher, multicast_value)
{
    auto sig = rsig::signal<std::string>{};
    auto a = std::string{};
    auto b = std::string{};

    sig.connect([&](std::string value) { a = std::move(value); });
    sig.connect([&](std::string value) { b = std::move(value); });

    sig.emit(std::string{"Hello"});

    EXPECT_EQ(a, "Hello");
    EXPECT_EQ(b, "Hello");
}

TEST(dispatcher, reference_argument)
{
    auto sig = rsig::signal<int&>{};
    auto value = 0;

    sig.connect([](int& v) { ++v; });
    sig.connect([](int& v) { ++v; });

    sig.emit(value);

    EXPECT_EQ(value, 2);
}

TEST(dispatcher, move_only_observer)
{
    auto sig = rsig::signal<int>{};
    auto result = 0;
    auto ptr = std::make_unique<int>(40);

    sig.connect([&, ptr = std::move(ptr)](int value) {
        result = *ptr + value;
    });

    EXPECT_EQ(sig.emit(2), 1u);
    EXPECT_EQ(result, 42);

    EXPECT_EQ(sig.emit(3), 1u);
    EXPECT_EQ(result, 43);
}

TEST(dispatcher, observer_identity)
{
    auto sig = rsig::signal<>{};
    auto result = 0;

    sig.connect([&, count = 0]() mutable {
        result = ++count;
    });

    sig.emit();
    EXPECT_EQ(result, 1);

    sig.emit();
    EXPECT_EQ(result, 2);
}

TEST(dispatcher, invalid_observer)
{
    auto sig = rsig::signal<>{};
    auto null_fun = static_cast<void(*)()>(nullptr);

    EXPECT_THROW(sig.connect(nullptr), std::invalid_argument);
    EXPECT_THROW(sig.connect(null_fun), std::invalid_argument);
    EXPECT_THROW(sig.connect(std::function<void()>{}), std::invalid_argument);
    EXPECT_THROW(sig.connect({}), std::invalid_argument);
    EXPECT_EQ(sig.emit(), 0u);
}

TEST(dispatcher, member_function_observer)
{
    struct receiver
    {
        int value = 0;

        void set(int v)
        {
            value = v;
        }
    };

    auto sig = rsig::signal<receiver&, int>{};
    auto target = receiver{};

    sig.connect(&receiver::set);
    EXPECT_EQ(sig.emit(target, 42), 1u);
    EXPECT_EQ(target.value, 42);
}
