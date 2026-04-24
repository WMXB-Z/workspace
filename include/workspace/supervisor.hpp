#pragma once
#include <cassert>
#include <condition_variable>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>
#include <workspace/utility.hpp>
#include <workspace/workbranch.hpp>

namespace wsp {
namespace details {

// workbranch supervisor
class supervisor {
    using tick_callback_t = std::function<void()>;

private:
    bool stop = false;

    size_t wmin = 0;    //监督的WorkBranch 实例允许的最小worker工作线程数量
    size_t wmax = 0;    //监督的WorkBranch 实例允许的最大worker工作线程数量
    unsigned tout = 0;  //监督线程等待时间，会被修改
    const unsigned tval = 0;    //监督线程等待时间的默认值，构造函数中初始化后不再修改

    tick_callback_t tick_cb = {};   //初始化一个空的函数对象，作为监督线程每次检查前的回调函数，用户可以通过 set_tick_cb() 方法设置具体的回调函数。

    std::mutex spv_lok;
    std::condition_variable thrd_cv;

    autothread<join> worker;
    // 被监管的 WorkBranch 对象的地址列表，监督线程会定期检查这些 WorkBranch 的状态，并根据任务数量动态调整工作线程数量。
    std::vector<workbranch*> branches;

public:
    /**
     * @brief construct a supervisor
     * @param min_wokrs min nums of workers
     * @param max_wokrs max nums of workers
     * @param time_interval  time interval between each check
     */

    // - min_wokrs: 监督的 WorkBranch 实例允许的最小工作线程数量。
    // - max_wokrs: 监督的 WorkBranch 实例允许的最大工作线程数量。
    // - time_interval: 监控检查时间间隔，单位为毫秒，默认为 500ms。
    // 构造函数会启动一个独立的线程来执行监督任务，定期检查受监督的 WorkBranch 实例的状态，并根据任务数量动态调整工作线程数量。
    explicit supervisor(int min_wokrs, int max_wokrs, unsigned time_interval = 500):
        wmin(min_wokrs),
        wmax(max_wokrs), 
        tout(time_interval), 
        tval(time_interval), 
        tick_cb([] {}), 
        worker(std::thread(&supervisor::mission, this)){
        assert(min_wokrs >= 0 && max_wokrs > 0 && max_wokrs > min_wokrs);
    }

    supervisor(const supervisor&) = delete; //禁止拷贝构造
    supervisor(supervisor&&) = delete;      //禁止移动构造
    
    ~supervisor() {
        {
            std::lock_guard<std::mutex> lock(spv_lok);
            stop = true;
            thrd_cv.notify_one();
        }
    }

public:
    /**
     * @brief start supervising a workbranch
     * @param wbr reference of workbranch
     */
    void supervise(workbranch& wbr) {
        std::lock_guard<std::mutex> lock(spv_lok);
        branches.emplace_back(&wbr);    //把要监管的线程池分支wbr的对象地址，存进branches容器里
    }

    /**
     * @brief suspend the supervisor
     * @param timeout the longest waiting time
     */
    // 主动挂起监管线程，unsigned timeout = -1相当于无符号最大值
    void suspend(unsigned timeout = -1) {
        std::lock_guard<std::mutex> lock(spv_lok);
        tout = timeout;
    }

    // 主动唤醒监管线程
    void proceed() {
        {
            std::lock_guard<std::mutex> lock(spv_lok);
            tout = tval;
        }
        thrd_cv.notify_one();
    }

    /**
     * @brief Always execute callback before taking a rest
     * @param cb callback function
     */
    void set_tick_cb(tick_callback_t cb) {
        tick_cb = cb;
    }

private:
    // loop func
    void mission() {
        while (!stop) {
            try {
                    {
                        std::unique_lock<std::mutex> lock(spv_lok);
                        for (auto pbr : branches) {
                            // get info
                            auto tknums = pbr->num_tasks();
                            auto wknums = pbr->num_workers();
                            // adjust
                            if (tknums) {   //有任务时才增加线程数量
                                assert(wknums <= wmax);  // Avoid wrong usage
                                size_t nums = std::min(wmax - wknums, tknums - wknums);
                                for (size_t i = 0; i < nums; ++i) {
                                    pbr->add_worker();  // quick add
                                }   
                            } else if (wknums > wmin) { //没有任务时才减少线程数量
                                pbr->del_worker();  // slow dec
                            }
                        }
                        if (!stop) 
                            // 等待规定时间tout，才会进行下一次监管；或者被proceed()提前唤醒
                            thrd_cv.wait_for(lock, std::chrono::milliseconds(tout));
                    }
                    
                    // 支持在每个监控周期结束时执行回调函数tick_cb，适用于日志记录、指标收集或自定义逻辑
                    tick_cb();  

                } catch (const std::exception& e) {
                std::cerr << "workspace: supervisor[" << std::this_thread::get_id() << "] caught exception:\n  \
                what(): " << e.what()
                          << '\n'
                          << std::flush;
            }
        }
    }
};

}  // namespace details
}  // namespace wsp