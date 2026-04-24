#include <workspace/workspace.hpp>

#include "timewait.h"

// 提交空任务，仅能测试线程的调度开销，n个workbanch，每个work=1
int main(int argn, char** argvs) {
    int task_nums, thread_nums;
    if (argn == 3) {
        thread_nums = atoi(argvs[1]);
        task_nums = atoi(argvs[2]);
    } else {
        fprintf(stderr, "Invalid parameter! usage: [threads + tasks]\n");
        return -1;
    }
    wsp::workspace spc;
    for (int i = 0; i < thread_nums; ++i) {
        spc.attach(new wsp::workbranch());  //默认每个线程池分支中，只有一个线程
    }
    auto time_cost = timewait([&] {
        auto task = [] { /* empty task */ };
        for (int i = 0; i < task_nums / 10; ++i) {
            spc.submit<wsp::task::seq>(task, task, task, task, task, task, task, task, task, task);
        }
        spc.for_each([](wsp::workbranch& each) { each.wait_tasks(); });
    });
    std::cout << "threads: " << std::left << std::setw(2) << thread_nums << " |  tasks: " << task_nums
              << "  |  time-cost: " << time_cost << " (s)" << std::endl;
}