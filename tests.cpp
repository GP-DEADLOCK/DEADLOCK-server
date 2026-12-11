#include "game.h"
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <fstream>
#include <iostream>
#include <mutex>
#include <semaphore>
#include <stdexcept>
#include <thread>
#include <vector>
#include <cmath>

void check(bool result,const char* message) {
    if(!result) throw std::runtime_error(message);
}
Snapshot snapshot() {
    Snapshot value{};
    check(GetGameSnapshot(&value,sizeof value)==1,"snapshot ABI");
    return value;
}
void tick(int count=1) {
    for(int i=0;i<count;++i) check(UpdateGame(1.f/60)==1,"tick");
}
void input(int player,int x,int y,int held=0,int pressed=0) {
    Input value{x,y,held,pressed};
    check(SubmitPlayerInput(player,&value)==1,"input");
}
void moveTo(int player,int axis,float target) {
    for(int i=0;i<400;++i) {
        auto actor=snapshot().actors[player];
        if(actor.escaped) return;
        float distance=target-(axis==0?actor.x:actor.y);
        if(std::abs(distance)<.055f) { input(player,0,0); return; }
        int direction=distance>0?1:-1;
        input(player,axis==0?direction:0,axis==1?direction:0);
        tick();
    }
    auto a=snapshot().actors[player];
    std::cerr<<"player "<<player<<" at "<<a.x<<','<<a.y<<" axis "<<axis<<" target "<<target<<'\n';
    throw std::runtime_error("could not reach scripted position");
}
void operatingSystems() {
    std::atomic<int> lost{0}, atomic{0};
    int guarded=0;
    std::mutex lock;
    std::barrier barrier(2);
    auto work=[&] {
        for(int i=0;i<1000;++i) {
            int local=lost.load();
            barrier.arrive_and_wait();
            lost.store(local+1);
            barrier.arrive_and_wait();
            atomic.fetch_add(1);
            std::lock_guard guard(lock);
            ++guarded;
        }
    };
    { std::jthread a(work), b(work); }
    check(lost==1000 && atomic==2000 && guarded==2000,"Lost Update comparison");
    std::counting_semaphore<3> stock(3);
    check(stock.try_acquire() && stock.try_acquire() && stock.try_acquire() && !stock.try_acquire(),"stock limit");
    std::binary_semaphore start(0), ended(0);
    std::jthread worker([&] { start.acquire(); stock.acquire(); ended.release(); });
    start.release();
    stock.release();
    ended.acquire();
}
void paths() {
    std::array<int32_t,25> grid{};
    std::array<int32_t,25> route{};
    grid[12]=Wall;
    check(FindGridPath(grid.data(),5,5,10,14,route.data(),25)==6,"shortest route around wall");
    for(int row=0;row<5;++row) grid[row*5+2]=Barrier;
    check(FindGridPath(grid.data(),5,5,10,14,route.data(),25)==-1,"unreachable");
    grid[12]=Floor;
    check(FindGridPath(grid.data(),5,5,10,14,route.data(),25)==4,"path restored");
}
void contention() {
    GameConfig config;
    config.biteDelay=3500;
    config.zombieSpeed=.1f;
    config.fuses=15;
    config.ammoStock=1;
    config.barrierTime=.25f;
    check(InitializeGame(&config,sizeof config) && StartGame(123),"contention start");
    for(int i=0;i<2;++i) {
        moveTo(i,0,11.5f);
        moveTo(i,1,10.5f);
        input(i,1,0);
        tick();
        input(i,0,0);
    }
    input(0,0,0,0,Build);
    input(1,0,0,0,Build);
    tick();
    auto s=snapshot();
    check(s.mapVersion==1 && s.actors[0].barriers+s.actors[1].barriers==3,"one same-tile barrier");
    tick(20);
    check(snapshot().mapVersion==2,"barrier expiration invalidates paths");
    for(int i=0;i<2;++i) {
        moveTo(i,0,3.5f);
        moveTo(i,1,13.5f);
    }
    input(0,0,0,0,Use);
    input(1,0,0,0,Use);
    tick();
    s=snapshot();
    check(s.ammoStock==0 && s.actors[0].ammo+s.actors[1].ammo==24,"one shared ammo reservation");
    for(int i=0;i<2;++i) {
        moveTo(i,1,7.5f);
        moveTo(i,1,3.5f);
        moveTo(i,0,2.5f);
    }
    input(0,0,0,0,Use);
    input(1,0,0,0,Use);
    tick();
    check(snapshot().fuses==1,"same furniture grants one fuse");
    ShutdownGame();
    config.time=.1f;
    check(InitializeGame(&config,sizeof config) && StartGame(123),"restart before timeout");
    tick(12);
    check(snapshot().phase==Lose,"timeout defeats both");
    RequestStopGame();
    check(!UpdateGame(0),"stop releases current session");
}
void play(int parallel) {
    GameConfig config;
    config.parallel=parallel;
    config.bite=1;
    config.biteDelay=3500;
    config.zombieSpeed=.1f;
    config.powerTime=.25f;
    check(InitializeGame(&config,sizeof config) && StartGame(42),"start");
    auto s=snapshot();
    check(s.workers==(parallel?6:0) && s.phase==Search,"worker count");
    input(0,0,0,0,Build);
    input(1,0,0,0,Build);
    tick();
    check(snapshot().mapVersion==1,"occupied tile and successful barrier");
    moveTo(0,1,7.5f);
    for(int room=0;room<5;++room) {
        float left=float(1+room*5);
        moveTo(0,0,left+2.5f);
        moveTo(0,1,3.5f);
        moveTo(0,0,left+1.5f);
        input(0,0,0,Use,Use); tick();
        moveTo(0,0,left+2.5f);
        moveTo(0,1,2.5f);
        input(0,0,0,Use,Use); tick();
        moveTo(0,1,1.5f);
        moveTo(0,0,left+1.5f);
        input(0,0,0,Use,Use); tick();
        moveTo(0,0,left+2.5f);
        moveTo(0,1,7.5f);
    }
    check(snapshot().fuses==4 && snapshot().phase==Gather,"four unique fuses");
    std::array<GameEvent,64> events{};
    int empty=0, fuses=0;
    while(int count=PollGameEvents(events.data(),int(events.size())))
        for(int i=0;i<count;++i) {
            if(events[i].kind==Empty) ++empty;
            if(events[i].kind==Found) ++fuses;
        }
    check(empty==11 && fuses==4,"four finds and eleven empty searches");
    moveTo(0,0,13.5f);
    moveTo(0,1,12.5f);
    moveTo(1,1,12.5f);
    input(0,0,0,Use,Use); input(1,0,0,Use,Use); tick();
    check(snapshot().phase==Gather,"mount fuses");
    input(0,0,0,Use,Use); input(1,0,0,Use,Use); tick();
    s=snapshot();
    check(s.phase==Power && s.operatorId==0 && s.actors[2].target==1,"generator and retarget");
    float x=s.actors[0].x, progress=s.progress;
    input(0,1,0,Shoot,Build);
    input(1,1,0);
    tick(10);
    s=snapshot();
    check(s.progress==progress && s.actors[0].x==x && s.actors[0].ammo==8 && s.actors[1].x>14.5f,"operator locked and partner moves");
    input(1,0,0);
    input(0,0,0,Use);
    tick(20);
    check(snapshot().phase==Escape && snapshot().actors[2].target==0,"generator completed");
    int completions=0;
    while(int count=PollGameEvents(events.data(),int(events.size())))
        for(int i=0;i<count;++i) if(events[i].kind==Powered) ++completions;
    check(completions==1,"single power completion event");
    moveTo(1,0,24.5f);
    moveTo(1,1,13.5f);
    check(snapshot().actors[1].escaped && snapshot().actors[5].target==0,"one escaped and retargeted");
    moveTo(0,0,24.5f);
    moveTo(0,1,13.5f);
    check(snapshot().phase==Win,"both escaped");
    ShutdownGame();
    check(!UpdateGame(0),"shutdown");
}
void benchmark() {
    using Clock=std::chrono::steady_clock;
    std::ofstream csv("measurements.csv");
    check(bool(csv),"open CSV");
    csv<<"experiment,size,mode,workers,iterations,microseconds,checksum\n";
    for(int size:{32,64,128}) for(int dynamic:{0,1}) for(int workers:{1,2,4}) {
        const auto measure=[&](int id) {
            std::vector<int32_t> map(size*size), solution(size*size);
            int total=0;
            for(int i=id;i<128;i+=workers) {
                if(dynamic) map[(i*17)%(size*size-2)+1]=Barrier;
                total+=FindGridPath(map.data(),size,size,0,size*size-1,solution.data(),size*size);
                if(dynamic) map[(i*17)%(size*size-2)+1]=Floor;
            }
            return total;
        };
        std::array<int,4> checksum{};
        auto start=Clock::now();
        if(workers==1) checksum[0]=measure(0);
        else {
            std::vector<std::jthread> threads;
            for(int i=0;i<workers;++i) threads.emplace_back([&,i]{ checksum[i]=measure(i); });
        }
        auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
        csv<<"astar,"<<size<<','<<(dynamic?"dynamic":"fixed")<<','<<workers<<",128,"<<us<<','
           <<checksum[0]+checksum[1]+checksum[2]+checksum[3]<<'\n';
    }
    for(float period:{.2f,.5f,1.f}) for(int parallel:{0,1}) {
        GameConfig config;
        config.parallel=parallel;
        config.targetPeriod=period;
        config.biteDelay=3500;
        check(InitializeGame(&config,sizeof config) && StartGame(42),"benchmark start");
        auto start=Clock::now();
        tick(1200);
        auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
        csv<<"tick,26,"<<period<<','<<(parallel?6:0)<<",1200,"<<us<<','<<snapshot().phase<<'\n';
        ShutdownGame();
    }
    for(bool copy:{false,true}) {
        constexpr int size=64, iterations=64;
        std::mutex mapMutex;
        std::array<int32_t,size*size> map{};
        std::atomic<int> checksum{0};
        auto start=Clock::now();
        {
            std::array<std::jthread,4> threads;
            for(auto& thread:threads) thread=std::jthread([&] {
                std::array<int32_t,size*size> grid{}, route{};
                for(int i=0;i<iterations/4;++i) {
                    std::unique_lock guard(mapMutex);
                    map[size+1]=(i%2==0)?Wall:Floor;
                    if(copy) { grid=map; guard.unlock(); }
                    checksum.fetch_add(FindGridPath(copy?grid.data():map.data(),size,size,0,
                        size*size-1,route.data(),int(route.size())),std::memory_order_relaxed);
                }
            });
        }
        auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
        csv<<"map_lock,64,"<<(copy?"snapshot":"full")<<",4,64,"<<us<<','<<checksum.load()<<'\n';
    }
    for(bool polling:{false,true}) {
        constexpr int iterations=4000;
        std::binary_semaphore ready(0), done(0);
        std::atomic<int> submitted{0}, completed{0};
        int checksum=0;
        auto start=Clock::now();
        {
            std::jthread worker([&] {
                for(int i=1;i<=iterations;++i) {
                    if(polling) while(submitted.load(std::memory_order_acquire)<i) std::this_thread::yield();
                    else ready.acquire();
                    checksum += i;
                    if(polling) completed.store(i,std::memory_order_release);
                    else done.release();
                }
            });
            for(int i=1;i<=iterations;++i) {
                if(polling) {
                    submitted.store(i,std::memory_order_release);
                    while(completed.load(std::memory_order_acquire)<i) std::this_thread::yield();
                } else {
                    ready.release();
                    done.acquire();
                }
            }
        }
        auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
        csv<<"wait,0,"<<(polling?"atomic_poll":"semaphore")<<",1,"<<iterations<<','<<us<<','<<checksum<<'\n';
    }
    for(bool reserve:{false,true}) {
        constexpr int iterations=16000;
        int stock=3, used=0;
        std::mutex mutex;
        std::counting_semaphore<3> permits(3);
        auto start=Clock::now();
        {
            std::array<std::jthread,4> threads;
            for(auto& thread:threads) thread=std::jthread([&] {
                for(int i=0;i<iterations/4;++i) {
                    std::lock_guard lock(mutex);
                    if(reserve&&!permits.try_acquire()) continue;
                    --stock;
                    ++used;
                    ++stock;
                    if(reserve) permits.release();
                }
            });
        }
        check(stock==3 && used==iterations,"benchmark inventory invariant");
        auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
        csv<<"stock,3,"<<(reserve?"semaphore_mutex":"mutex")<<",4,"<<iterations<<','<<us<<','<<used<<'\n';
    }
}
int main() try {
    operatingSystems(); std::cout<<"PASS counters and semaphores\n";
    paths(); std::cout<<"PASS A* and dynamic grid\n";
    contention(); std::cout<<"PASS shared fuse, stock and barrier, expiry and timeout\n";
    play(0); std::cout<<"PASS scripted serial escape\n";
    play(1); std::cout<<"PASS scripted parallel escape and teardown\n";
    benchmark(); std::cout<<"PASS measurements.csv\n";
} catch(const std::exception& failure) {
    ShutdownGame();
    std::cerr<<failure.what()<<'\n';
    return 1;
}

