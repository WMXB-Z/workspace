#pragma once
#include <cstdlib>
#include <cstddef>
#include <utility>
#include <deque>
#include <functional>
#include <future>
#include <type_traits>
#include <vector>

namespace wsp {
namespace details {

// type trait(类型特征)
// 兼容不同编译器和 C++ 标准下获取函数返回类型的方法
#if defined(_MSC_VER)   //判断是否是MSVC编译器
#if _MSVC_LANG >= 201703L   //通过版本号判断是否是c++17版本
template <typename F, typename... Args>
using result_of_t = std::invoke_result_t<F, Args...>;
#else
template <typename F, typename... Args>
using result_of_t = typename std::result_of<F(Args...)>::type;
#endif
#else   //非MSVC编译器
#if __cplusplus >= 201703L  //通过版本号判断是否是c++17版本。
template <typename F, typename... Args>
using result_of_t = std::invoke_result_t<F, Args...>;
#else   //非c++17的版本
template <typename F, typename... Args>
using result_of_t = typename std::result_of<F(Args...)>::type;
#endif
#endif

// type trait
struct normal {};    // normal task (for type inference)
struct urgent {};    // urgent task (for type inference)
struct sequence {};  // sequence tasks (for type inference)

// function_: try to avoid heap allocation
template<typename Signature, size_t InlineSize = 64 - sizeof(void*)>
class function_;

// 默认情况下，任何类型都不是 function_
template<typename T>
struct is_function_ : std::false_type {};

// 模版特化：如果类型是 function_<R, N>，那么 is_function_ 就返回 true
template<typename R, size_t N>
struct is_function_<function_<R, N>> : std::true_type {};

// 自己实现一个简化版的 std::function。存储任意可调用对象（函数、lambda、functor），并像函数一样调用它。
template<typename R, typename... Args, size_t InlineSize>
class function_<R(Args...), InlineSize> {
private:
    struct callable_base {  //抽象接口，作用：统一调用不同类型的函数对象，lambda、函数指针、functor都通过这个接口进行调用
        virtual R invoke(Args&&...) = 0;    //真正调用函数
        virtual void move_into(void* buffer) = 0;   //作用：用于移动构造，把当前对象 move 到 buffer
        virtual void clone_into(void* buffer) const = 0;    //作用：用于拷贝构造，复制对象到 buffer
        virtual ~callable_base() = default;     //作用：析构函数，通过基类指针删除对象时安全
    };

    //小对象实现，小对象放在栈上
    template<typename F>
    struct callable_impl : callable_base {  
        F f;

        //参数初始化，用参数来初始化成员
        // ClassName(参数列表) : 成员1(参数), 成员2(参数), 基类(参数){ // 构造函数体}
        template<typename U>
        callable_impl(U&& fn) : f(std::forward<U>(fn)) {}   

        // 展开参数包，std::forward<Args>(args)...表示
        // std::forward<Arg1>(arg1),
        // std::forward<Arg2>(arg2),
        // ...
        R invoke(Args&&... args) override {
            return f(std::forward<Args>(args)...);
        }

        // 用于在指定内存地址buffer上（栈上）构造对象
        void move_into(void* buffer) override {
            new (buffer) callable_impl(std::move(f));
        }

        void clone_into(void* buffer) const override {
            new (buffer) callable_impl(f);
        }
    };

    // 确定小对象的大小
    template <typename T>
        struct callable_size {
        static constexpr size_t value = sizeof(callable_impl<T>);
    };
    
    //大对象实现，大对象放到堆上
    template<typename F>
    struct heap_callable_impl : callable_base { 
        F* pf;

        // 定义默认构造函数
        heap_callable_impl() : pf(nullptr) {} ;

        // 定义模版构造函数（接受任意可调用对象）
        template<typename U>
        heap_callable_impl(U&& fn) : pf(new F(std::forward<U>(fn))) {}

        // 禁用拷贝构造和拷贝赋值
        // 不允许拷贝的原因：pf 是指针，如果拷贝会造成 双重释放（double free）。
        // 默认拷贝构造是 逐成员复制（member-wise copy），也叫浅拷贝（shallow copy）。
        // 对于指针类型成员pf，默认拷贝响相当于拷贝指针的值，而不是指针指向的内存，这就导致了两个指针指向同一块区域
        heap_callable_impl(const heap_callable_impl&) = delete;
        heap_callable_impl& operator=(const heap_callable_impl&) = delete;

        // 移动构造和移动赋值，让编译器生成默认实现，对于包含裸指针的类：移动是安全的，拷贝是危险的
        heap_callable_impl(heap_callable_impl&&) = default;
        heap_callable_impl& operator=(heap_callable_impl&&) = default;

        // 该类对象析构时，释放指针的资源
        ~heap_callable_impl() {  delete pf; }

        R invoke(Args&&... args) override {
            return (*pf)(std::forward<Args>(args)...);
        }

        void move_into(void* buffer) override {
            auto pc = new (buffer) heap_callable_impl();
            pc->pf = pf;
            pf = nullptr;
        }

        void clone_into(void* buffer) const override {
            new (buffer) heap_callable_impl(*pf);
        }
    };

public:
    // constexpr = 编译期可求值的常量
    // 变量 → 编译期常量
    // 函数 → 编译期可调用
    // 好处 → 数组大小、模板参数、性能优化
    // 编译器常量：不分配内存，编译器直接把值写到使用它的地方（类似宏替换），存放在代码段
    // 非静态const成员：每个对象都有自己的 x，占对象内存，随对象一起分配
    // static成员：属于类本身，不随对象存在，
        // 对于const整型（int / size_t 等），编译器可以直接在编译期展开 → 不占实际存储空间
        // 对于非整型或运行期初始化：需要在 全局静态区 分配一份存储
    static constexpr size_t inline_size = InlineSize;   

    function_() = default;
    function_(std::nullptr_t) {}

    // 定义拷贝构造
    function_(const function_& other) {
        if (other.callable) {
            other.callable->clone_into(buffer);
            callable = reinterpret_cast<callable_base*>(&buffer);
        }
    }

    // 定义移动构造
    function_(function_&& other) noexcept {
        if (other.callable) {
            other.callable->move_into(buffer);
            callable = reinterpret_cast<callable_base*>(&buffer);
            other.callable = nullptr;
        }
    }


    // 定义大对象的构造函数模板（对象实例放到堆上）
    template<typename F,
        typename T = typename std::decay<F>::type,
        typename std::enable_if<!is_function_<T>::value, int>::type = 0,
        typename std::enable_if<(callable_size<T>::value > InlineSize), int>::type = 0>
    function_(F&& f) {
        new (buffer) heap_callable_impl<T>(std::forward<F>(f));
        callable = reinterpret_cast<callable_base*>(&buffer);
    }

    // 定义小对象的构造函数模版（对象实例放栈上）
    template<typename F,
        typename T = typename std::decay<F>::type,
        typename std::enable_if<!is_function_<T>::value, int>::type = 0,
        typename std::enable_if<(callable_size<T>::value <= InlineSize), int>::type = 0>
    function_(F&& f) {
        new (buffer) callable_impl<T>(std::forward<F>(f));
        callable = reinterpret_cast<callable_base*>(&buffer);
    }

    // 定义拷贝赋值
    function_& operator=(const function_& other) {
        if (this != &other) {
            reset();
            if (other.callable) {
                other.callable->clone_into(buffer);
                callable = reinterpret_cast<callable_base*>(&buffer);
            }
        }
        return *this;
    }

    // 定义移动赋值
    function_& operator=(function_&& other) noexcept {
        if (this != &other) {
            reset();
            if (other.callable) {
                other.callable->move_into(buffer);
                callable = reinterpret_cast<callable_base*>(&buffer);
                other.callable = nullptr;
            }
        }
        return *this;
    }

    ~function_() {
        reset();
    }

    void reset() {
        if (callable) {
            callable->~callable_base();
            callable = nullptr;
        }
    }

    // 操作符重载，重载类型转换运算符bool(),作用：把对象转换为某个类型，这里是bool，const 表示不会修改对象状态
    // explicit：表示禁止隐式转换，即bool b = f，会报错
    explicit operator bool() const {
        return callable != nullptr;
    }

    // 操作符重载，重载运算符（）
    R operator()(Args... args) const {
        if (!callable)
            throw std::bad_function_call();
        return callable->invoke(std::forward<Args>(args)...);
    }

private:
    // buffer始终在function_ 内，但buffer里面的对象可能：
    // 1）对象本身就在 buffer 内（小对象，栈或堆视 function_ 所在）
    // 2）对象在堆上，buffer 里只存管理指针（大对象）
    // 实际在调用调用 clone_into(buffer) 或 move_into(buffer) 时，会进行判断：
    // 1）小对象（≤ InlineSize）：
    // callable_impl 直接构造在 buffer 内
    // buffer 里就存放了 整个对象的内容
    // 2）大对象（> InlineSize）：
    // heap_callable_impl 构造在 buffer 内
    // buffer 内只存放一个 指向堆上对象的指针
    // 实际的大对象在堆上
    alignas(std::max_align_t) char buffer[InlineSize];
    callable_base* callable = nullptr;
};


// using task_t = std::function<void()>;
// 表示可以存储任何无参、无返回值的可调用对象
using task_t = function_<void()>;

/**
 * @brief std::future collector
 * @tparam T return type
 */

// 是什么：异步任务的结果管理队列
// 有什么用：把多个异步任务的结果装进一个容器里，并提供便捷的操作接口
template <typename T>
class futures {
    std::deque<std::future<T>> futs;

public:
    using iterator = typename std::deque<std::future<T>>::iterator;
    // wait for all futures
    // wait() 会阻塞当前线程直到对应的 future 完成,作用：等待所有异步任务完成
    void wait() {
        for (auto& each : futs) {
            each.wait();
        }
    }

    // 返回当前存储的 future 个数
    size_t size() {
        return futs.size();
    }

    /**
     * @brief get set of result
     * @return std::vector<T>
     */
    std::vector<T> get() {
        std::vector<T> res;
        for (auto& each : futs) {
            res.emplace_back(each.get());
        }
        return res;
    }

    // 返回 deque 的迭代器
    iterator end() {
        return futs.end();
    }
    iterator begin() {
        return futs.begin();
    }

    // 添加 future 的函数
    void add_back(std::future<T>&& fut) {
        futs.emplace_back(std::move(fut));
    }
    void add_front(std::future<T>&& fut) {
        futs.emplace_front(std::move(fut));
    }

    // 遍历函数,对所有 future 执行 deal(each)
    void for_each(std::function<void(std::future<T>&)> deal) {
        for (auto& each : futs) {
            deal(each);
        }
    }
    void for_each(const iterator& first, std::function<void(std::future<T>&)> deal) {
        for (auto it = first; it != end(); ++it) {
            deal(*it);
        }
    }
    void for_each(const iterator& first, const iterator& last, std::function<void(std::future<T>&)> deal) {
        for (auto it = first; it != last; ++it) {
            deal(*it);
        }
    }

    // 操作符重载，支持通过下标[]访问 future
    auto operator[](size_t idx) -> std::future<T>& {
        return futs[idx];
    }
};

}  // namespace details
}  // namespace wsp
