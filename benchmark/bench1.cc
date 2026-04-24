#include "timewait.h"
#include "workspace/workspace.hpp"

// class Obj {
//     char pad[64];
// };

// 提交空任务，仅能测试线程的调度开销，1个workbanch，其中work=n个
int main(int argn, char** argvs) {
    int task_nums, thread_nums;
    if (argn == 3) {
        thread_nums = atoi(argvs[1]);
        task_nums = atoi(argvs[2]);
    } else {
        fprintf(stderr, "Invalid parameter! usage: [threads + tasks]\n");
        return -1;
    }

    wsp::workbranch wb(thread_nums, wsp::waitstrategy::balance);

    // 1）无任务开销，仅测试调度/同步开销
    auto task = [] {};
    // 2）cpu计算密集型
    // auto task = [] {
    //     volatile double x = 0;
    //     for (int i = 0; i < 100000; ++i)
    //         x += std::sqrt(i); // CPU 计算
    // };
    // 3）I/O密集型
    // auto task = [] {
    //     std::this_thread::sleep_for(std::chrono::milliseconds(1)); // 模拟 I/O
    // };

    // 把外部作用域里用到的变量，全部用“引用”的方式捕获进lambda表达式里，这里是你为了访问wb和task_nums这两个变量
    auto time_cost = timewait([&] {
        for (int i = 0; i < task_nums; ++i) {
            wb.submit(task);
        }

        // 让任务全部执行完
        wb.wait_tasks();
    });

    std::cout << "threads: " << std::left << std::setw(2) << thread_nums << " |  tasks: " << task_nums
              << "  |  time-cost: " << time_cost << " (s)" << std::endl;
}