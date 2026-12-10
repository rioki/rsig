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
    //! @note The connection struct is to be considered opaque to the user.
    struct connection
    {
        connection_id                     id = 0u;
        std::weak_ptr<basic_signal_state> wstate;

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

    //! A thread safe signal multiplexer.
    //!
    //! @note The signal class is thread safe. You can connect, disconnect and
    //! emit from multiple threads, just keep the object alive. The thread that
    //! emits the signal is the same that will call the functions. The signal
    //! is secured by a mutex, thus it may create contention when emitting
    //! a signal with a function that runs long.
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
        //! @param fun the lambda function that will be called when emit is called.
        //! @return the connection for this observer
        //!
        //! @warning If the context, like lambda captures, lifetime is shorter
        //! than the signal, the observer must be disconnected.
        connection connect(fun_t fun)
        {
            assert(state);
            return connection{
                .id     = state->connect(std::move(fun)),
                .wstate = state
            };
        }

        //! Disconnect an observer.
        //!
        //! @param con the connection returned by connect
        void disconnect(connection con)
        {
            assert(state);
            state->disconnect(con.id);
        }

        //! Emit a signal.
        //!
        //! Calls all observer functions with the given arguments and returns
        //! the number of called functions.
        //!
        //! @param args the values of this signal event
        //! @return the number of called functions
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

    template <typename... Args>
    using signal = basic_signal<serial_dispatch, Args...>;

    //! Helper for Automatic Disconnection
    //!
    //! The slot class takes a connection and will safely disconenct from
    //! the signal, if the signal still exists. The signal and slot may have
    //! varying lifetimes and this will handle it gracefully.
    class slot
    {
    public:
        //! Create empty slot.
        slot() = default;

        //! Assign a connection to a slot.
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

        //! Dissconnect from signal, if present and valid.
        //!
        //! @note Callign disconnect is allways safe. The worst that
        //! can happen is that is does nothing.
        void disconnect()
        {
            conn.disconnect();
        }

    private:
        rsig::connection conn;
    };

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
