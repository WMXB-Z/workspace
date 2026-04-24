#include <iostream>
#include <workspace/workspace.hpp>
#define TID() std::this_thread::get_id()

int main() {
    using namespace wsp;
    wsp::workspace space;  // c++ 中声明一个对象”本身就意味着创建对象
    // 创建一个workspace对象，得到对应的标识类对象b1、b2
    auto b1 = space.attach(new wsp::workbranch(2));
    auto b2 = space.attach(new wsp::workbranch(2));
    // 创建一个 supervisor 对象，得到对应的标识类对象sp
    auto sp = space.attach(new wsp::supervisor(2, 4, 1000));

    // 输出一下b1、b2的地址信息，验证它们确实是不同的对象，并且通过重载的运算符<<直接输出它们的地址信息
    if (b1 != b2) 
        std::cout << "b1[" << b1 << "] != b2[" << b2 << "]" << std::endl;
    if (b1 < b2) 
        std::cout << "b1[" << b1 << "] <  b2[" << b2 << "]" << std::endl;

    // 通过标识类中重载的运算符[]，获得对应的workbranch对象、supervisor对象，并让supervisor监督它们
    space[sp].supervise(space[b1]);
    space[sp].supervise(space[b2]);

    // 测试A和B两个普通任务
    space.submit([] { std::cout << TID() << " exec task A" << std::endl; });
    space.submit([] { std::cout << TID() << " exec task B" << std::endl; });

    // 测试线程池暂停功能（用于进行系统减压）
    space.for_each([](wsp::workbranch& each) { each.wait_tasks(); });

    // 测试将b1从workspace管理中移除
    auto br = space.detach(b1);
    std::cout << "workspace still maintain: [" << b2 << "]" << std::endl;
    std::cout << "workspace no longer maintain: [" << b1 << "]" << std::endl;

    // 通过get_ref获得对象，来测试普通任务C
    auto& ref = space.get_ref(b2);
    ref.submit<task::nor>([] { std::cout << TID() << " exec task C" << std::endl; });

    // wait for tasks done
    space.for_each([](wsp::workbranch& each) { each.wait_tasks(); });
}