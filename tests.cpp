#include "game.h"
#include "laboratory.h"
#include <algorithm>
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

void goTo(int player,int destination) {
    auto s=snapshot();
    auto& actor=s.actors[player];
    int start=laboratory::at(int(actor.x),int(actor.y));
    if(s.phase!=Escape) s.tiles[laboratory::exit]=Wall;
    for(int i=0;i<6;++i) {
        if(i==player || s.actors[i].escaped) continue;
        int at=laboratory::at(int(s.actors[i].x),int(s.actors[i].y));
        if(at!=start) s.tiles[at]=Wall;
    }
    std::array<int32_t,Cells> route{};
    int count=FindGridPath(s.tiles,Width,Height,start,destination,route.data(),Cells);
    check(count>=0,"script path");
    for(int i=0;i<count;++i) {
        int from=i==0?start:route[i-1];
        int at=route[i], axis=from/Width==at/Width?0:1;
        moveTo(player,axis,axis==0?at%Width+.5f:at/Width+.5f);
    }
}
void verifyLayout() {
    GameConfig config;
    config.parallel=0;
    check(InitializeGame(&config,sizeof config) && StartGame(42),"layout start");
    auto a=snapshot();
    check(Width==48 && Height==36 && a.phase==Search && a.required==4 && a.fuses==0,"map ABI and starting fuses");
    check(std::count(a.tiles,a.tiles+Cells,Furniture)==15,"15 furniture tiles");
    auto accessible=[&](int to) {
        std::array<int32_t,Cells> route{};
        return FindGridPath(a.tiles,Width,Height,laboratory::spawn[0],to,route.data(),Cells)>=0;
    };
    for(int i:laboratory::furniture) {
        check(a.tiles[i]==Furniture && (a.appearance[i]&0xf)!=0,"furniture type and room");
        check(accessible(i-1)||accessible(i+1)||accessible(i-Width)||accessible(i+Width),"furniture accessible");
    }
    int props[6]{};
    for(auto [tile,prop]:laboratory::decorations) {
        check(a.tiles[tile]==(prop==laboratory::Pipe?Wall:Decor) &&
              a.appearance[tile]>>laboratory::decorShift==prop,"decoration render and collision data");
        if(prop!=laboratory::Pipe) {
            ++props[a.appearance[tile]&15];
            check(!accessible(tile),"solid decoration rejects path destination");
        }
    }
    check(props[1]==5 && props[2]==5 && props[3]==5 && props[4]==4 && props[5]==4,"room decoration counts");
    for(int i=0;i<Cells;++i)
        if(a.tiles[i]==Floor || a.tiles[i]==Heal) check(accessible(i),"no isolated floor or recovery tile");
    for(const auto& actor:a.actors) {
        check(actor.x>0 && actor.x<Width && actor.y>0 && actor.y<Height,"valid world coordinates");
        int i=laboratory::at(int(actor.x),int(actor.y));
        check(a.tiles[i]==Floor && accessible(i),"valid actor spawn");
    }
    for(int at:laboratory::chokes) {
        check(a.tiles[at]==Floor && accessible(at) && (a.appearance[at]&0x100),"reachable marked choke");
        bool narrow=(a.tiles[at-1]==Wall&&a.tiles[at+1]==Wall)||(a.tiles[at-Width]==Wall&&a.tiles[at+Width]==Wall);
        check(narrow,"one-tile choke");
    }
    check(accessible(laboratory::generator-1)&&accessible(laboratory::exit),"generator and exit route");
    for(int tile:laboratory::generatorFootprint) {
        check(a.tiles[tile]==Generator && !accessible(tile),"generator footprint is solid");
        check(accessible(tile-Width) && accessible(tile+Width),"generator accessible from both sides");
    }
    check(a.tiles[laboratory::at(23,17)]!=Wall && a.tiles[laboratory::at(20,15)]==Wall, "central bypass and cover");
    std::ofstream map("lab48-map.txt");
    check(bool(map),"map report");
    for(int y=0;y<Height;++y) {
        for(int x=0;x<Width;++x) {
            int i=laboratory::at(x,y);
            char mark=".#F?GEAMHBRD"[a.tiles[i]];
            if(a.tiles[i]==Floor && (a.appearance[i]&15)) mark=char('0'+(a.appearance[i]&15));
            if(a.appearance[i]&0x100) mark='+';
            for(unsigned j=0;j<laboratory::spawn.size();++j)
                if(laboratory::spawn[j]==i) mark=char('p'+j);
            for(unsigned j=0;j<laboratory::zombies.size();++j)
                if(laboratory::zombies[j]==i) mark="abcd"[j];
            map<<mark;
        }
        map<<'\n';
    }
    ShutdownGame();
    check(InitializeGame(&config,sizeof config) && StartGame(123),"new seed");
    auto b=snapshot();
    for(int i:laboratory::furniture)
        check(b.tiles[i]==a.tiles[i] && b.appearance[i]==a.appearance[i],"seed does not expose fuse placement");
    ShutdownGame();
}
void contention() {
    using laboratory::at;
    GameConfig config;
    config.graceTime=90;
    config.fuses=15;
    config.ammoStock=1;
    config.barrierTime=.25f;
    check(InitializeGame(&config,sizeof config) && StartGame(123),"contention start");
    goTo(0,at(23,28)); goTo(1,at(25,28));
    input(0,1,0); input(1,-1,0); tick();
    input(0,0,0,0,Build); input(1,0,0,0,Build); tick();
    auto s=snapshot();
    check(s.tiles[at(24,28)]==Barrier && s.mapVersion==1 &&
           s.actors[0].barriers+s.actors[1].barriers==3,"one same-tile barrier");
    tick(20);
    check(snapshot().mapVersion==2,"barrier expiration invalidates paths");
    goTo(0,at(4,32)); goTo(1,at(5,31));
    input(0,0,0,0,Use); input(1,0,0,0,Use); tick();
    s=snapshot();
    check(s.ammoStock==0 && s.actors[0].ammo+s.actors[1].ammo==24,"one shared ammo reservation");
    goTo(0,at(3,4)); goTo(1,at(4,5));
    input(0,0,0,Use,Use); input(1,0,0,Use,Use); tick(TickRate);
    check(snapshot().fuses==1,"same furniture grants one fuse");
    ShutdownGame();
    config.time=.1f;
    check(InitializeGame(&config,sizeof config) && StartGame(123),"restart before timeout");
    tick(12);
    check(snapshot().phase==Lose,"timeout defeats both");
    RequestStopGame();
    check(!UpdateGame(0),"stop releases current session");
}
std::array<bool,15> play(int parallel,uint32_t seed,float* measuredPowerSpeed=nullptr,float* measuredSoloSpeed=nullptr) {
    using laboratory::at;
    GameConfig config;
    config.parallel=parallel;
    config.bite=1;
    config.biteDelay=3500;
    config.zombieSpeed=.02f;
    config.patrolSpeed=.01f;
    config.powerTime=.25f;
    check(InitializeGame(&config,sizeof config) && StartGame(seed),"start");
    auto s=snapshot();
    check(s.workers==(parallel?6:0) && s.phase==Search,"worker count");
    std::array<bool,15> discovered{};
    std::array<GameEvent,64> events{};
    int empty=0, fuses=0;
    for(unsigned i=0;i<laboratory::furniture.size();++i) {
        int tile=laboratory::furniture[i];
        goTo(0,tile+Width);
        input(0,0,0,Use,Use); tick(TickRate);
        check(snapshot().tiles[tile]==Searched,"furniture searched once");
        while(int count=PollGameEvents(events.data(),int(events.size())))
            for(int j=0;j<count;++j) {
                if(events[j].kind==Empty) ++empty;
                if(events[j].kind==Found) { ++fuses; discovered[i]=true; }
            }
    }
    check(snapshot().fuses==4 && snapshot().phase==Gather,"four unique fuses");
    check(empty==11 && fuses==4,"four finds and eleven empty searches");
    goTo(0,at(42,31)); goTo(1,at(44,30));
    input(0,0,0,Use,Use); input(1,0,0,Use,Use); tick();
    check(snapshot().phase==Gather,"mount fuses");
    input(0,0,0,Use,Use); input(1,0,0,Use,Use); tick();
    s=snapshot();
    check(s.phase==Power && s.operatorId==0 && s.actors[2].target==1,"generator and retarget");
    float x=s.actors[0].x, px=s.actors[1].y, progress=s.progress;
    input(0,1,0,Shoot,Build); input(1,0,-1);
    float peakPowerSpeed=0;
    for(int frame=0;frame<10;++frame) {
        tick();
        auto next=snapshot();
        for(int i=2;i<6;++i) {
            check(next.actors[i].target==1 && next.actors[i].ai!=Patrol,"all zombies join forced pursuit");
            peakPowerSpeed=std::max(peakPowerSpeed,TickRate*std::hypot(
                next.actors[i].x-s.actors[i].x,next.actors[i].y-s.actors[i].y));
        }
        s=next;
    }
    check(std::abs(peakPowerSpeed-config.powerChaseSpeed)<.002f,"measured power pursuit velocity");
    if(measuredPowerSpeed) *measuredPowerSpeed=peakPowerSpeed;
    s=snapshot();
    check(s.progress==progress && s.actors[0].x==x && s.actors[0].ammo==8 && s.actors[1].y<px,"operator locked and partner moves");
    input(1,0,0); input(0,0,0,Use); tick(20);
    check(snapshot().phase==Escape && snapshot().actors[2].target==0,"generator completed");
    int completions=0;
    while(int count=PollGameEvents(events.data(),int(events.size())))
        for(int i=0;i<count;++i) if(events[i].kind==Powered) ++completions;
    check(completions==1,"single power completion event");
    goTo(1,laboratory::exit);
    check(snapshot().actors[1].escaped && snapshot().actors[5].target==0,"one escaped and retargeted");
    auto solo=snapshot();
    float peakSoloSpeed=0;
    for(int frame=0;frame<10;++frame) {
        tick();
        auto next=snapshot();
        for(int i=2;i<6;++i) {
            check(next.actors[i].target==0,"survivor is the only pursuit target");
            peakSoloSpeed=std::max(peakSoloSpeed,TickRate*std::hypot(
                next.actors[i].x-solo.actors[i].x,next.actors[i].y-solo.actors[i].y));
        }
        solo=next;
    }
    check(std::abs(peakSoloSpeed-config.powerChaseSpeed)<.002f,"measured survivor pursuit velocity");
    if(measuredSoloSpeed) *measuredSoloSpeed=peakSoloSpeed;
    goTo(0,laboratory::exit);
    check(snapshot().phase==Win,"both escaped");
    ShutdownGame();
    check(!UpdateGame(0),"shutdown");
    return discovered;
}
void balanceAndDetour() {
    using laboratory::at;
    std::ofstream csv("lab48-difficulty-validation.csv");
    check(bool(csv),"validation CSV");
    csv<<"scenario,measurement,value,unit\n";
    float powerSpeed=0, soloSpeed=0;
    play(1,42,&powerSpeed,&soloSpeed);
    csv<<"last_survivor,peak_zombie_speed,"<<soloSpeed<<",tiles_per_second\n";
    csv<<"power,peak_zombie_speed,"<<powerSpeed<<",tiles_per_second\n";
    GameConfig config;
    check(InitializeGame(&config,sizeof config) && StartGame(42),"default balance start");
    auto initial=snapshot();
    tick(TickRate*5);
    auto grace=snapshot();
    for(int i=2;i<6;++i)
        check(initial.actors[i].x==grace.actors[i].x && initial.actors[i].y==grace.actors[i].y &&
              grace.actors[i].ai==Idle && grace.pathCounts[i-2]==0,"full five-second grace");
    float traveled=0, maxStep=0;
    auto previous=grace.actors[2];
    for(int i=0;i<TickRate;++i) {
        tick();
        auto current=snapshot().actors[2];
        float step=std::hypot(current.x-previous.x,current.y-previous.y);
        traveled+=step;
        maxStep=std::max(maxStep,step);
        previous=current;
    }
    check(std::abs(traveled-config.zombieSpeed)<.002f &&
          maxStep<=config.zombieSpeed/TickRate+.00001f,"measured persistent pursuit velocity");
    csv<<"default,grace,5,seconds\n"
       <<"default,zombie_a_distance_in_one_second,"<<traveled<<",tiles\n"
       <<"default,max_zombie_a_step,"<<maxStep<<",tiles\n";
    ShutdownGame();

    config.graceTime=20;
    check(InitializeGame(&config,sizeof config) && StartGame(42),"chase speed start");
    goTo(0,at(13,8));
    int elapsed=int(std::lround((config.time-snapshot().remaining)*TickRate));
    tick(20*TickRate-elapsed);
    previous=snapshot().actors[2];
    tick(TickRate);
    auto chased=snapshot().actors[2];
    float chaseSpeed=chased.x-previous.x;
    check(chased.ai==Chase && std::abs(chaseSpeed-config.zombieSpeed)<.002f,"measured zombie chase velocity");
    csv<<"default,zombie_a_chase_distance_in_one_second,"<<chaseSpeed<<",tiles\n";
    ShutdownGame();

    check(InitializeGame(&config,sizeof config) && StartGame(42),"attack start");
    goTo(0,at(7,9));
    auto s=snapshot();
    int used=int(std::lround((config.time-s.remaining)*TickRate));
    tick(20*TickRate-used);
    check(snapshot().actors[0].hp==100,"no grace-period damage");
    tick();
    check(snapshot().actors[0].hp==90,"first bite after grace");
    tick(89);
    check(snapshot().actors[0].hp==90,"no premature second bite");
    tick();
    check(snapshot().actors[0].hp==80,"second bite at 90 ticks");
    csv<<"attack,zombie_bite_interval,90,ticks\n";
    ShutdownGame();

    config.graceTime=20;
    config.zombieSpeed=.001f;
    config.patrolSpeed=.001f;
    config.targetPeriod=.01f;
    config.barrierTime=1;
    check(InitializeGame(&config,sizeof config) && StartGame(42),"live detour start");
    goTo(0,at(7,11));
    input(0,0,-1); tick();
    input(0,0,0);
    int approachTicks=int(std::lround((config.time-snapshot().remaining)*TickRate));
    tick(20*TickRate-approachTicks+1);
    auto before=snapshot();
    check(before.actors[2].ai==Chase,"visible player within six tiles acquires Chase");
    input(0,0,0,0,Build); tick();
    auto blocked=snapshot();
    int choke=at(7,10);
    check(blocked.tiles[choke]==Barrier && blocked.mapVersion==before.mapVersion+1,"live choke barrier");
    check(blocked.pathCounts[0]>before.pathCounts[0],"zombie takes longer return route");
    check(std::find(blocked.paths,blocked.paths+blocked.pathCounts[0],choke)==blocked.paths+blocked.pathCounts[0],
          "live route excludes barricade");
    check(std::find(before.paths,before.paths+before.pathCounts[0],choke)!=before.paths+before.pathCounts[0],
          "original live path used choke");
    input(0,0,0,0,Use); tick();
    auto recovered=snapshot();
    check(recovered.tiles[choke]==Floor && recovered.mapVersion==blocked.mapVersion+1 &&
          recovered.pathCounts[0]==before.pathCounts[0] && recovered.actors[0].barriers==config.barriers,
          "active zombie replans immediately after recovery");
    csv<<"choke_7_10,recovered,"<<recovered.pathCounts[0]<<",edges\n";
    input(0,0,0,0,Build); tick();
    blocked=snapshot();
    input(0,0,-1); tick(12);
    check(snapshot().actors[0].y>=11.22f,"character cannot cross barricade");
    input(0,0,0);
    tick(TickRate+1);
    auto reopened=snapshot();
    check(reopened.tiles[choke]==Floor && reopened.mapVersion==blocked.mapVersion+1 &&
          reopened.pathCounts[0]==before.pathCounts[0],"expired barricade restores route");
    goTo(1,at(7,9));
    input(0,0,1); input(1,0,1); tick();
    input(0,0,0,0,Build); input(1,0,0,0,Build); tick();
    input(1,1,0); tick(17);
    input(1,0,0);
    auto isolated=snapshot();
    check(isolated.tiles[choke]==Barrier && isolated.tiles[at(7,12)]==Barrier &&
          isolated.actors[2].ai==Blocked && isolated.pathCounts[0]==0,"sealed player alcove produces Blocked");
    tick(TickRate+1);
    check(snapshot().actors[2].ai!=Blocked,"blocked AI recovers after expiration");
    for(int i=0;i<3;++i) {
        auto state=snapshot();
        int count=state.pathCounts[0];
        for(int j=0;j<count;++j) check(state.tiles[state.paths[j]]!=Barrier,"no path crosses active barriers");
        tick();
    }
    csv<<"choke_7_10,unblocked,"<<before.pathCounts[0]<<",edges\n"
       <<"choke_7_10,blocked,"<<blocked.pathCounts[0]<<",edges\n"
       <<"choke_7_10,expired,"<<reopened.pathCounts[0]<<",edges\n";
    std::cout<<"Measured zombie A: "<<traveled<<" tiles/s; choke (7,10): "<<before.pathCounts[0]
             <<" -> "<<blocked.pathCounts[0]<<" -> "<<reopened.pathCounts[0]<<" edges\n";
    ShutdownGame();
}
void verifyAwareness() {
    using laboratory::at;
    GameConfig config;
    config.graceTime=20;
    config.zombieSpeed=.001f;
    config.patrolSpeed=.001f;
    config.biteDelay=100;
    config.barrierTime=20;
    config.persistentChase=0;
    auto releaseGrace=[&] {
        int used=int(std::lround((config.time-snapshot().remaining)*TickRate));
        tick(20*TickRate-used+1);
    };
    auto goal=[](const Snapshot& state,int zombie) {
        return state.paths[(zombie+1)*Cells-1]-1;
    };

    check(InitializeGame(&config,sizeof config) && StartGame(42),"range scenario start");
    goTo(0,at(30,8));
    moveTo(0,0,30.7f);
    releaseGrace();
    check(snapshot().actors[3].ai==Patrol,"visible beyond eight tiles remains in Patrol");
    moveTo(0,0,29.5f);
    check(snapshot().actors[3].ai==Chase,"crossing eight-tile threshold acquires Chase");
    moveTo(0,0,30.7f);
    check(snapshot().actors[3].ai==Chase,"already observed target retained beyond eight tiles");
    ShutdownGame();

    check(InitializeGame(&config,sizeof config) && StartGame(42),"wall scenario start");
    goTo(0,at(8,12));
    releaseGrace();
    check(snapshot().actors[2].ai==Patrol,"wall occludes player inside six tiles");
    ShutdownGame();

    check(InitializeGame(&config,sizeof config) && StartGame(42),"memory scenario start");
    goTo(0,at(7,11));
    input(0,0,-1); tick();
    input(0,0,0);
    releaseGrace();
    check(goal(snapshot(),0)==at(7,11),"Chaser aims at observed tile");
    input(0,0,0,0,Build); tick();
    goTo(0,at(7,14));
    check(snapshot().actors[2].ai==Chase && goal(snapshot(),0)==at(7,11),
          "occluded player movement does not leak into the pursuit goal");
    tick(4*TickRate);
    check(snapshot().actors[2].ai==Searching,"loss grace transitions to Search");
    tick(6*TickRate);
    check(snapshot().actors[2].ai==Patrol,"Search expires to Patrol");
    ShutdownGame();

    check(InitializeGame(&config,sizeof config) && StartGame(42),"interception scenario start");
    goTo(0,at(21,6));
    releaseGrace();
    moveTo(0,0,22.5f);
    tick(TickRate);
    auto intercept=snapshot();
    check(intercept.actors[3].ai==Chase && goal(intercept,1)==at(25,6),
          "Interceptor targets reachable tiles ahead of the last observed heading");
    ShutdownGame();

    config.zombieSpeed=1.6f;
    config.graceTime=10;
    check(InitializeGame(&config,sizeof config) && StartGame(42),"congestion scenario start");
    goTo(0,at(19,8));
    int used=int(std::lround((config.time-snapshot().remaining)*TickRate));
    tick(10*TickRate-used+1);
    check(snapshot().actors[3].ai==Chase,"doorway approach acquires target");
    moveTo(0,1,13.5f);
    bool crossed=false;
    for(int frame=0;frame<8*TickRate;++frame) {
        tick();
        auto state=snapshot();
        crossed |= state.actors[3].y>11.5f;
        for(int i=2;i<6;++i)
            for(int j=i+1;j<6;++j) {
                auto &a=state.actors[i], &b=state.actors[j];
                check(std::hypot(a.x-b.x,a.y-b.y)>=.459f,"zombie collision separation");
            }
    }
    check(crossed,"zombie progresses through one-tile doorway");
    ShutdownGame();
    std::cout<<"PASS zombie perception, memory, interception and doorway movement\n";
}
void recoveryAndSearch() {
    using laboratory::at;
    const int barrier=at(24,28);
    GameConfig config;
    config.graceTime=90;
    config.fuses=15;
    config.barrierTime=.25f;
    auto stageBarrier=[&] {
        check(InitializeGame(&config,sizeof config) && StartGame(42),"recovery fixture");
        goTo(0,at(23,28)); goTo(1,at(25,28));
        input(0,1,0); input(1,-1,0); tick();
        input(0,0,0,0,Build); input(1,0,0); tick();
        check(snapshot().tiles[barrier]==Barrier,"recovery fixture barrier");
    };
    stageBarrier();
    input(0,0,0,0,Use); input(1,0,0,0,Use); tick();
    auto s=snapshot();
    check(s.tiles[barrier]==Floor && s.mapVersion==2 && s.barrierStock==config.barrierStock &&
          s.actors[0].barriers+s.actors[1].barriers==4,"simultaneous recovery returns exactly one item");
    std::array<GameEvent,16> events;
    int recoveries=0;
    for(int n=PollGameEvents(events.data(),int(events.size()));n>0;--n)
        recoveries+=events[n-1].kind==RecoveredBarrier;
    check(recoveries==1,"single recovery event");
    ShutdownGame();

    stageBarrier();
    input(0,0,0,0,Build); input(1,0,0,0,Use); tick();
    s=snapshot();
    check(s.tiles[barrier]==Barrier && s.mapVersion==3 && s.actors[1].barriers==3 &&
          s.actors[0].barriers==0,"cross-owner recovery then same-cell placement");
    ShutdownGame();

    stageBarrier();
    tick(14);
    input(1,0,0,0,Use); tick();
    s=snapshot();
    check(s.tiles[barrier]==Floor && s.mapVersion==2 && s.actors[1].barriers==2,
          "expiry wins on expiration tick and returns no inventory");
    ShutdownGame();

    stageBarrier();
    input(1,0,0,0,Use);
    RequestStopGame();
    check(InitializeGame(&config,sizeof config) && StartGame(42),"restart with pending recovery");
    tick();
    s=snapshot();
    check(s.mapVersion==0 && s.actors[0].barriers==2 && s.actors[1].barriers==2,
          "pending recovery cannot cross session boundary");

    goTo(0,at(3,4)); goTo(1,at(4,5));
    const int furniture=snapshot().interactTiles[0];
    check(furniture>=0 && snapshot().tiles[furniture]==Furniture,"furniture fixture");
    input(0,0,0,Use,Use); tick(30);
    check(std::abs(snapshot().searchProgress[0]-.5f)<.001f,"half-second search progress");
    input(0,0,0); tick();
    check(snapshot().tiles[furniture]==Furniture && snapshot().searchProgress[0]==0,"release cancels search");
    auto before=snapshot();
    input(0,0,1,Use|Shoot,Use); input(1,0,0,Use,Use); tick(59);
    s=snapshot();
    check(s.tiles[furniture]==Furniture && s.fuses==0 && s.actors[0].y==before.actors[0].y &&
          s.actors[0].ammo==before.actors[0].ammo,"search locks movement and firing for 59 ticks");
    tick();
    s=snapshot();
    check(s.tiles[furniture]==Searched && s.fuses==1 && s.searchProgress[0]==0 &&
          s.searchProgress[1]==0,"concurrent search completes once at 60 ticks");
    ShutdownGame();
    std::cout<<"PASS simultaneous recovery, expiry, replacement, restart and furniture hold\n";
}
void benchmark() {
    using Clock=std::chrono::steady_clock;
    std::ofstream csv("lab48-difficulty-benchmarks.csv");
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
        csv<<"tick,48,"<<period<<','<<(parallel?6:0)<<",1200,"<<us<<','<<snapshot().phase<<'\n';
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
    verifyLayout(); std::cout<<"PASS 48x36 layout and hidden state\n";
    auto layout=play(0,42); check(layout==play(1,42),"fixed seed replay"); check(layout!=play(1,123),"changed seed changes hidden sites");
    balanceAndDetour(); verifyAwareness(); recoveryAndSearch(); benchmark(); std::cout<<"PASS lab48 validation and benchmarks\n";
} catch(const std::exception& failure) {
    ShutdownGame();
    std::cerr<<failure.what()<<'\n';
    return 1;
}
