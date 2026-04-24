#pragma once
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <workspace/autothread.hpp>
#include <workspace/taskqueue.hpp>
#include <workspace/utility.hpp>

namespace wsp {

// 并发/线程调度策略配置
enum class waitstrategy {
    lowlatancy,  // 使用 std::this_thread::yield()进行忙等, 最小延迟，最高cpu占用.
    balance,     // 初始忙等待，然后max_spin_count短时间休眠,中等延迟,中等cpu占用.
    blocking     // 使用条件变量阻塞线程，直到有任务可用或满足条件,最高延迟,最低cpu占用.
};

namespace details {

class workbranch {
    // 效果等效于typedef,是C++11的语法
    using worker = autothread<detach>;
    using worker_map = std::map<worker::id, worker>;
    
    const int max_spin_count = 10000;// 休眠时间上限
    waitstrategy wait_strategy = {};// 这是在定义一个 waitstrategy 变量，并把它初始化为“默认值（0）”

    size_t decline = 0;            // 要“退出”的 worker 数量
    size_t task_done_workers = 0;  // 没有可执行任务、并且已经按照supervisor的要求，成功进入“等待点（safe point）”的 worker 数量
    size_t waiting_finished_worker = 0;
    bool is_waiting = false;        // 标记当前是否在执行 `wait_tasks()`
    bool destructing = false;       // 标记当前是否在析构

    worker_map workers = {};
    taskqueue<task_t> tq = {};  // 任务队列

    // 线程协调工具
    // 互斥锁，在线程的管理上（停止、唤醒协调、进程退出等）方面用的都是同一把锁，即全部串行在同一个 mutex 上，但这样也没有关系，毕竟在任务的执行上未涉及到锁，所以不会影响任务执行的并发程度
    // 建议使用不同的 mutex 分别保护不同的共享资源，以提高并发性能
    std::mutex lok = {};                            

    // 条件变量	         等待它的线程	                         阻塞条件（什么时候睡）	         被唤醒的语义
    // task_cv	        普通工作线程（worker）	                 没任务、没退出、没控制信号	     有新任务 / 状态变化
    // task_done_cv	    调用 wait_tasks() 的线程            	还有 worker 没进入等待态	    worker 已全部“暂停”或者暂停时间timeout到了
    // thread_cv	    被wait_tasks()暂停的工作线程（worker）   is_waiting == true	           supervisor 允许继续工作
    // waiting_finished	调用wait_tasks()的线程	                还有 worker 没完全恢复	       所有 worker 已恢复
    std::condition_variable task_cv = {};  
    std::condition_variable task_done_cv = {};  
    std::condition_variable thread_cv = {};      
    std::condition_variable waiting_finished = {}; 

public:
    /**
     * @brief construct function
     * @param wks initial number of workers
     * @param strategy wait_strategy for workers (defaults to lowlatancy).
     */
    // explicit:阻止隐式类型转换。
    explicit workbranch(int wks = 1, waitstrategy strategy = waitstrategy::lowlatancy) {
        wait_strategy = strategy;

        for (int i = 0; i < std::max(wks, 1); ++i) {
            add_worker();  // worker
        }
    }

    // c++11语法：删除函数
    workbranch(const workbranch&) = delete;  // 禁止拷贝构造
    workbranch(workbranch&&) = delete;       // 禁止移动构造

    // 关闭线程池
    ~workbranch() {
        // 先上锁，锁住共享资源：workers，decline，destructing
        std::unique_lock<std::mutex> lock(lok);
        // 记录当前工作线程数量
        decline = workers.size();
        // 标志位置为True,表示正在析构
        destructing = true;

        // 如果是使用条件变量阻塞线程的策略，则要先唤醒所有task_cv下阻塞的线程
        if (wait_strategy == waitstrategy::blocking) 
            task_cv.notify_all();
        
        // 如果还有工作线程没退出（decline != 0），
        // 就阻塞析构线程；
        // 等所有工作线程都退出（decline == 0），
        // 析构继续，对象安全销毁。
        //CountDownLatch倒锁、倒计数锁存器的思想，c++20的标准库中有类似的实现std::latch
        thread_cv.wait(lock, [this] { return !decline; });  //这里虽然不会报错，但和工作线程停止的阻塞条件一样，存在歧义
    }

public:
    /**
     * @brief add one worker
     * @note O(logN)
     */
    void add_worker() {
        // lock 是一个 RAII 风格的“锁管理对象”
        // 构造时 自动加锁（mutex.lock()）
        // 析构时 自动解锁（mutex.unlock()）
        std::lock_guard<std::mutex> lock(lok);      // 加锁
        std::thread t(&workbranch::mission, this);  // 创建线程
        workers.emplace(t.get_id(), std::move(t));  // 存入 worker 容器

        // 作用域结束，lock被析构，自动解锁
    }

    /**
     * @brief delete one worker
     * @note O(1)
     */
    void del_worker() {
        std::lock_guard<std::mutex> lock(lok);
        if (workers.empty()) {
            throw std::runtime_error("workspace: No worker in workbranch to delete");
        } else {
            decline++;
            // 唤醒一个阻塞线程，看看是否退出
            if (wait_strategy == waitstrategy::blocking) task_cv.notify_one();
        }
    }

    /**
     * @brief Wait for all tasks done.
     * @brief This interface will pause all threads(workers) in workbranch to
     * relieve system's stress.
     * @param timeout timeout for waiting (ms)
     * @return return true if all tasks done
     */
    // 用于线程池暂停或系统减压，防止任务队列过载
    bool wait_tasks(unsigned timeout = -1) {
        bool res;
        {
            std::unique_lock<std::mutex> locker(lok);
            is_waiting = true;  // task_done_workers == 0

            // 唤醒所有阻塞在task_cv上的工作线程
            if (wait_strategy == waitstrategy::blocking) 
                task_cv.notify_all();
            
            // 阻塞主线程，直到lambda表达式返回true或超时
            // use ">=" to avoid supervisor delete workers
            //同步屏障1：等待所有worker进入等待态（safe point）或者等待时间到达（timeout），时间到达后会再检查阻塞条件，若不满足会返回false，不会再阻塞回去！
            // 作用：让所有worker都停下来，进入等待状态，达到系统减压的效果。
            res = task_done_cv.wait_for(locker, std::chrono::milliseconds(timeout), [this] {
                return task_done_workers >= workers.size();  
            });

            task_done_workers = 0;
            is_waiting = false;
        }
        // 唤醒所有阻塞在thread_cv上的工作线程
        thread_cv.notify_all();  // recover

        std::unique_lock<std::mutex> locker(lok);
        // 同步屏障2：将主线程阻塞waiting_finished上，从而保证等到所有worker恢复后，主线程才结束
        // 作用：确保所有worker都从等待状态恢复过来，继续处理任务
        waiting_finished.wait(locker, [this] { return waiting_finished_worker >= workers.size(); });
        waiting_finished_worker = 0;
        return res;
    }

public:
    /**
     * @brief get number of workers
     * @return number
     */
    size_t num_workers() {
        std::lock_guard<std::mutex> lock(lok);
        return workers.size();
    }

    /**
     * @brief get number of tasks in the task queue
     * @return number
     */
    size_t num_tasks() {
        return tq.length();
    }

public:
    /**
     * @brief async execute the task
     * @param task runnable object (normal)
     * @return void
     */

    // 这是一个“只接受返回void的任务”的线程池 submit 接口实现
    // 限制：只能提交返回void的函数
    // 包装：统一捕获任务内部抛出的异常
    // 行为：把任务丢进任务队列，并唤醒阻塞的工作线程

    // T = normal：任务类型，默认是 normal（普通任务）
    // F：传入的可调用对象类型（函数、lambda、函数对象）
    // R = details::result_of_t<F>：task 的返回值类型
    // DR = std::enable_if<std::is_void<R>::value>::type：SFINAE，用于约束只接受返回 void 的任务

    // typename std::enable_if<std::is_void<R>::value>::type：只在 T == normal 时启用此函数，返回 void
    template <
            typename T = normal, 
            typename F, 
            typename R = details::result_of_t<F>,
            typename DR = typename std::enable_if<std::is_void<R>::value>::type
    >
    auto submit(F&& task) -> typename std::enable_if<std::is_same<T, normal>::value>::type {
        tq.push_back([task] {
            try {
                task();
            } catch (const std::exception& ex) {
                std::cerr << "workspace: worker[" << std::this_thread::get_id()
                        << "] caught exception:\n  what(): " << ex.what() << '\n'
                        << std::flush;
            } catch (...) {
                std::cerr << "workspace: worker[" << std::this_thread::get_id() << "] caught unknown exception\n"
                        << std::flush;
            }
        });  
        
        // 若策略为 blocking，则在上述处理完后，需要尝试唤醒一个阻塞线程
        if (wait_strategy == waitstrategy::blocking) task_cv.notify_one();
    }

    /**
     * @brief async execute the task
     * @param task runnable object (urgent)
     * @return void
     */

    // 和上面代码唯一区别在于：任务进入队列的位置不同，从而改变了“执行优先级”。
    template <
            typename T, 
            typename F, 
            typename R = details::result_of_t<F>,
            typename DR = typename std::enable_if<std::is_void<R>::value>::type
    >
    auto submit(F&& task) -> typename std::enable_if<std::is_same<T, urgent>::value>::type {
        // 放入任务队列时，使用 push_front 而不是 push_back，使得该任务优先于之前的任务被执行
        tq.push_front([task] {
            try {
                task();
            } catch (const std::exception& ex) {
                std::cerr << "workspace: worker[" << std::this_thread::get_id()
                        << "] caught exception:\n  what(): " << ex.what() << '\n'
                        << std::flush;
            } catch (...) {
                std::cerr << "workspace: worker[" << std::this_thread::get_id() << "] caught unknown exception\n"
                        << std::flush;
            }
        });

        if (wait_strategy == waitstrategy::blocking) task_cv.notify_one();
    }

    /**
     * @brief async execute tasks
     * @param task runnable object (sequence)
     * @param tasks other parameters
     * @return void
     */

    // 一组任务按顺序执行
    template <typename T, typename F, typename... Fs>
    auto submit(F&& task, Fs&&... tasks) -> typename std::enable_if<std::is_same<T, sequence>::value>::type {
        tq.push_back([=] {
            try {
                this->rexec(task, tasks...);
            } catch (const std::exception& ex) {
                std::cerr << "workspace: worker[" << std::this_thread::get_id()
                        << "] caught exception:\n  what(): " << ex.what() << '\n'
                        << std::flush;
            } catch (...) {
                std::cerr << "workspace: worker[" << std::this_thread::get_id() << "] caught unknown exception\n"
                        << std::flush;
            }
        });
        if (wait_strategy == waitstrategy::blocking) task_cv.notify_one();
    }

    /**
     * @brief async execute the task
     * @param task runnable object (normal)
     * @return std::future<R>
     */

    // 有返回值的普通任务接口
    template <
            typename T = normal, 
            typename F, 
            typename R = details::result_of_t<F>,
            typename DR = typename std::enable_if<!std::is_void<R>::value, R>::type
    >
    auto submit(
        F&& task, 
        typename std::enable_if<std::is_same<T, normal>::value, normal>::type = {}
    )-> std::future<R> {
        // 将可调用对象chuan包装成std::function，统一调用接口
        std::function<R()> exec(std::forward<F>(task));

        std::shared_ptr<std::promise<R>> task_promise = std::make_shared<std::promise<R>>();
        tq.push_back([exec, task_promise] {
            try {
                task_promise->set_value(exec());    
            } catch (...) {
                try {
                    task_promise->set_exception(std::current_exception());
                } catch (const std::exception& ex) {
                    std::cerr << "workspace: worker[" << std::this_thread::get_id()
                            << "] caught exception:\n  what(): " << ex.what() << '\n'
                            << std::flush;
                } catch (...) {
                    std::cerr << "workspace: worker[" << std::this_thread::get_id() << "] caught unknown exception\n"
                            << std::flush;
                }
            }
        });

        if (wait_strategy == waitstrategy::blocking) 
            task_cv.notify_one();
        return task_promise->get_future();
    }

    /**
     * @brief async execute the task
     * @param task runnable object (urgent)
     * @return std::future<R>
     */

    // 有返回值的插队任务接口
    template <
            typename T, 
            typename F, 
            typename R = details::result_of_t<F>,
            typename DR = typename std::enable_if<!std::is_void<R>::value, R>::type
    >
    auto submit(
        F&& task, 
        typename std::enable_if<std::is_same<T, urgent>::value, urgent>::type = {}
    )-> std::future<R> {

        std::function<R()> exec(std::forward<F>(task));
        std::shared_ptr<std::promise<R>> task_promise = std::make_shared<std::promise<R>>();
        tq.push_front([exec, task_promise] {
            try {
                task_promise->set_value(exec());
            } catch (...) {
                try {
                    task_promise->set_exception(std::current_exception());
                } catch (const std::exception& ex) {
                    std::cerr << "workspace: worker[" << std::this_thread::get_id()
                            << "] caught exception:\n  what(): " << ex.what() << '\n'
                            << std::flush;
                } catch (...) {
                    std::cerr << "workspace: worker[" << std::this_thread::get_id() << "] caught unknown exception\n"
                            << std::flush;
                }
            }
        });
        if (wait_strategy == waitstrategy::blocking) task_cv.notify_one();
        return task_promise->get_future();
    }

private:
    // thread's default loop
    // 不断取任务 → 执行任务 → 根据策略等待 → 在需要时优雅退出或同步
    void mission() {
        task_t task;
        int spin_count = 0; //自旋计数器,用于 balance 等待策略中等待时间的调整

        while (true) {
            // 按c++的标准来说，对decline的读不加锁的话存在着数据竞争（但我觉得不会有问题），严格来说应该这样写：
            // std::atomic<int> decline{0};
            // if (decline.load(std::memory_order_relaxed) > 0)
            // 

            // tq.try_pop()从任务队列取任务
            // decline：表示需要退出的 worker 数量，<= 0：说明当前线程 不在“被裁员”名单
            if (decline <= 0 && tq.try_pop(task)) { //1）拿到任务且没有要求线程退出
                // 执行task
                task();
                spin_count = 0; //一旦干了活，自旋计数清零，表示线程是“有产出”的

            } else if (decline > 0) {   // 2）第一次判断，没有拿到任务，且线程被要求退出
                // 利用 lock_guard通过lok上锁，保护共享资源：workers，decline，is_waiting，destructing
                std::lock_guard<std::mutex> lock(lok);
                 // 第二次判断，decline--是为了防止多个线程同时判断 decline > 0，这里同时放在if条件中是为了语义完整，decline--也可以放在{}中
                if (decline > 0 && decline--) { 
                    workers.erase(std::this_thread::get_id());  //从 worker 集合中移除自己
                    if (is_waiting) //这个位置is_waiting若为true，则说明task_done_cv条件下有线程在阻塞
                        task_done_cv.notify_one();
                    if (destructing) //这个位置destructing若为true，则说明析构函数的线程在阻塞，可以唤醒，看看是否所有线程都退出了
                        //这里使用thread_cv来阻塞析构线程并不合理，建议使用单独的condition_variable，比如destruct_cv
                        thread_cv.notify_one();
                    return; 
                }
            } else {    //3) 没有拿到任务且没有被要求线程退出，那就说明要等待了
                // 线程的等待有两种情况：
                // 1、如果当前线程池正在执行 wait_tasks()，
                // 那么就进入等待状态，直到 wait_tasks() 结束，恢复工作；
                // 2、如果当前线程池没有在执行 wait_tasks()，说明是正常的工作线程，
                // 那么就根据 wait_strategy 选择等待方式，等待新任务或被唤醒
                if (is_waiting) {   
                    std::unique_lock<std::mutex> locker(lok);

                    task_done_workers++;    //进入等待点（safe point）的worker数量加1
                    //感觉是否加上if(task_done_workers>=worers.size())要更合适一些，可以避免多余的唤醒操作
                    task_done_cv.notify_one();  //尝试唤醒task_done_cv中的wait_tasks()线程，看看wait_tasks()是否可以结束等待了
                    
                    thread_cv.wait(locker, [this] { return !is_waiting; });

                    waiting_finished_worker++;  //从等待点恢复的worker数量加1
                    
                    // 当所有线程都恢复的时候，唤醒waiting_finished中的wait_tasks()线程，继续执行后续逻辑
                    if (waiting_finished_worker >= workers.size()) 
                        waiting_finished.notify_one();

                } else {
                    switch (wait_strategy) {    //普通空闲的工作线程会根据 wait_strategy 选择等待方式
                        // 方式一：忙等，使用 std::this_thread::yield() 让出 CPU 时间片
                        case waitstrategy::lowlatancy: {    
                            std::this_thread::yield();
                            break;
                        }
                        // 方式二：先忙等一段时间（spin_count < max_spin_count），再短暂休眠，降低 CPU 占用
                        case waitstrategy::balance: {
                            if (spin_count < max_spin_count) {
                                ++spin_count;
                                std::this_thread::yield();
                            } else {
                                // Just tell the system to suspend this thread in the shortest time
                                std::this_thread::sleep_for(std::chrono::nanoseconds(1));
                            }
                            break;
                        }
                        // 方式三：使用条件变量阻塞线程，直到有任务可用或满足条件，降低 CPU 占用，但增加响应时间
                        // 当这些状态改变时，worker 被唤醒的目的，并不一定是“继续干活”，
                        // 而有可能是为了“重新判断当前所处的状态，并跳转到正确的控制路径（包括阻塞到其他的阻塞条件队列上，或直接退出）
                        case waitstrategy::blocking: {
                            std::unique_lock<std::mutex> locker(lok);
                            task_cv.wait(
                                locker, 
                                [this] { 
                                    return num_tasks() > 0 
                                    || is_waiting 
                                    || destructing 
                                    || decline > 0; 
                                }
                            );
                            break;
                        }
                    }
                }
            }
        }
    }

    // recursive execute
    template <typename F>
    void rexec(F&& func) {
        func();
    }

    // recursive execute
    template <typename F, typename... Fs>
    void rexec(F&& func, Fs&&... funcs) {
        func();
        rexec(std::forward<Fs>(funcs)...);
    }
};

}  // namespace details
}  // namespace wsp





