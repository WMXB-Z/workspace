#pragma once
#include <cassert>
#include <list>
#include <map>
#include <memory>
#include <vector>
#include "workspace/supervisor.hpp"
#include "workspace/workbranch.hpp"

namespace wsp {

// task type
namespace task {
// Possess higher priority then "task::nor"
using urg = details::urgent;
// Possess lower  priority then "task::urg"
using nor = details::normal;
// Can be executed by a thread at a time
using seq = details::sequence;
}  // namespace task

// std::future collector
template <typename RT>
using futures = details::futures<RT>;
// An async working node
using workbranch = details::workbranch;
// workbranch supervisor
using supervisor = details::supervisor;

}  // namespace wsp

namespace wsp {
// Component manager
class workspace {
public:
    // worckbranch的标识类，用来标识一个workbranch对象
    class bid {
        workbranch* base = nullptr;
        friend class workspace; //声明 workspace是bid的友元类，允许workspace访问bid的私有成员

        public:
            bid(workbranch* b): base(b) {
            }

            bool operator==(const bid& other) {
                return base == other.base;
            }

            bool operator!=(const bid& other) {
                return base != other.base;
            }

            bool operator<(const bid& other) {
                return base < other.base;
            }

            // 重载非成员运算符<<，使得可以直接输出bid对象的地址信息
            friend std::ostream& operator<<(std::ostream& os, const bid& id) {
                os << (uint64_t)(id.base);
                return os;
            }
    };

    // supervisor的标识类，用来标识一个supervisor对象
    class sid {
        supervisor* base = nullptr;
        friend class workspace;

    public:
        sid(supervisor* b): base(b) {
        }

        bool operator==(const sid& other) {
            return base == other.base;
        }
        bool operator!=(const sid& other) {
            return base != other.base;
        }
        bool operator<(const sid& other) {
            return base < other.base;
        }

        friend std::ostream& operator<<(std::ostream& os, const sid& id) {
            os << (uint64_t)(id.base);
            return os;
        }
    };

private:
    using branch_lst = std::list<std::unique_ptr<workbranch>>;
    using superv_map = std::map<const supervisor*, std::unique_ptr<supervisor>>;
    using pos_t = branch_lst::iterator;

    pos_t cur = {};
    branch_lst branches;
    superv_map supervs;

public:
    explicit workspace() = default;
    ~workspace() {
        supervs.clear();
        branches.clear();
    }
    workspace(const workspace&) = delete;
    workspace(workspace&&) = delete;

    /**
     * @brief attach a workbranch
     * @param br ptr (heap memory)
     * @return id
     * @note O(1)
     */
    bid attach(workbranch* br) {
        assert(br != nullptr);
        branches.emplace_back(br);
        cur = branches.begin();  // reset cursor
        return bid(br);
    }
    /**
     * @brief attach a supervisor
     * @param sp ptr (heap memory)
     * @return id
     * @note O(1)
     */
    sid attach(supervisor* sp) {
        assert(sp != nullptr);
        supervs.emplace(sp, sp);
        return sid(sp);
    }

    /**
     * @brief detach workbranch by id
     * @param id branch's id
     * @return std::unique_ptr<workbranch>
     * @note O(n)
     */
    // 从 branches 容器里“摘”出一个workbranch对象，把它的所有权转移给调用者，并从容器中移除它
    auto detach(bid id) -> std::unique_ptr<workbranch> {
        for (auto it = branches.begin(); it != branches.end(); it++) {
            if (it->get() == id.base) { 
                // 判断拿出的对象是否是当前游标指向的对象，如果是，就把游标前移，保证游标始终指向一个有效的对象（因为当前对象即将被移除）
                if (cur == it) 
                    forward(cur);
                // release()的作用:
                // 1、返回内部的裸指针
                // 2、把 unique_ptr 置为空
                // 3、不 delete 对象
                auto ptr = it->release();
                // 从容器中删除这个空 unique_ptr，不会 delete workbranch，因为资源已经被 release() 交出来了
                branches.erase(it);
                // 用裸指针重新包一层 unique_ptr，作为返回值交给调用者，所有权正式完成转移
                return std::unique_ptr<workbranch>(ptr);
            }
        }
        return nullptr;
    }
    /**
     * @brief detach supervisor by id
     * @param id supervisor's id
     * @return std::unique_ptr<supervisor>
     * @note O(logn)
     */
    auto detach(sid id) -> std::unique_ptr<supervisor> {
        auto it = supervs.find(id.base);
        if (it == supervs.end()) {
            return nullptr;
        } else {
            auto ptr = it->second.release();
            supervs.erase(it);
            return std::unique_ptr<supervisor>(ptr);
        }
    }

    /**
     * @brief travel all the workbranchs and deal each of them
     * @param deal <void(workbranch&)> how to deal with the work branch
     */
    // 遍历所有workbranch对象，并对每个对象执行deal函数指定的操作
    void for_each(std::function<void(workbranch&)> deal) {
        for (auto& each : branches) {
            deal(*(each.get()));
        }
    }

    /**
     * @brief travel all the supervisors and deal each them
     * @param deal <void(supervisor&)> how to deal with the supervisor
     */
    void for_each(std::function<void(supervisor&)> deal) {
        for (auto& each : supervs) {
            deal(*(each.second.get()));
        }
    }

    /**
     * @brief get ref of workbranch by id
     * @param id workbranch's id
     * @return reference of the workbranch
     * @note O(1)
     */
    // 重载运算符[]，通过workspace[bid]的方式，将标识类对象bid转换成workbranch对象
    auto operator[](bid id) -> workbranch& {
        return (*id.base);
    }
    /**
     * @brief get ref of supervisor by id
     * @param id supervisor's id
     * @return reference of the supervisor
     * @note O(1)
     */
    auto operator[](sid id) -> supervisor& {
        return (*id.base);
    }

    /**
     * @brief get reference of workbranch
     * @param id workbranch's id
     * @return reference
     * @note O(1)
     */
    // 与重载运算符的功能等价，get_ref相当于提供明确、语义化的接口。
    auto get_ref(bid id) -> workbranch& {
        return *id.base;
    }
    /**
     * @brief get reference of supervisor
     * @param id supervisor's id
     * @return reference
     * @note O(1)
     */
    auto get_ref(sid id) -> supervisor& {
        return *id.base;
    }

    /**
     * @brief async execute a task
     * @tparam T task type
     * @param task runnable object
     */
    template <typename T = task::nor, typename F, typename R = details::result_of_t<F>,
              typename DR = typename std::enable_if<std::is_void<R>::value>::type>
    void submit(F&& task) {
        assert(branches.size() > 0);

        // 获得branchs容器中当前游标指向的workbranch对象和下一个workbranch对象，
        // 比较它们的任务数量，把任务提交给任务较少的那个workbranch，以达到负载均衡的效果。
        auto this_br = cur->get();
        auto next_br = forward(cur)->get();

        if (next_br->num_tasks() < this_br->num_tasks()) {
            // std::forward实现完美转发，把task参数原封不动地传递给next_br的submit方法
            next_br->submit<T>(std::forward<F>(task));
        } else {
            this_br->submit<T>(std::forward<F>(task));
        }
    }
    /**
     * @brief async execute a task
     * @tparam T task type
     * @tparam R task's return type
     * @param task runnable object
     * @return std::future<R>
     */
    template <typename T = task::nor, typename F, typename R = details::result_of_t<F>,
              typename DR = typename std::enable_if<!std::is_void<R>::value, R>::type>
    auto submit(F&& task) -> std::future<R> {
        assert(branches.size() > 0);
        auto this_br = cur->get();
        auto next_br = forward(cur)->get();
        if (next_br->num_tasks() < this_br->num_tasks()) {
            return next_br->submit<T>(std::forward<F>(task));
        } else {
            return this_br->submit<T>(std::forward<F>(task));
        }
    }
    /**
     * @brief async execute tasks
     * @param task runnable object (sequnce)
     * @return void
     */
    template <typename T, typename F, typename... Fs>
    auto submit(F&& task, Fs&&... tasks) -> typename std::enable_if<std::is_same<T, task::seq>::value>::type {
        assert(branches.size() > 0);
        auto this_br = cur->get();
        auto next_br = forward(cur)->get();
        if (next_br->num_tasks() < this_br->num_tasks()) {
            return next_br->submit<T>(std::forward<F>(task), std::forward<Fs>(tasks)...);
        } else {
            return this_br->submit<T>(std::forward<F>(task), std::forward<Fs>(tasks)...);
        }
    }

private:
    // 实现了一个forward函数，用来在branches容器中循环前进游标cur：即如果游标到底，则回到开头；否则就前进一步
    // 保证每次提交任务时都能在workbranch对象之间轮流分配任务，达到负载均衡的效果。
    const pos_t& forward(pos_t& this_pos) {
        if (++this_pos == branches.end()) {
            this_pos = branches.begin();
        }
        return this_pos;
    }
};

}  // namespace wsp
