#include "game.h"
#include "laboratory.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <random>
#include <semaphore>
#include <thread>
#include <vector>

namespace {
constexpr float Step = 1.f / TickRate;
constexpr int Door = laboratory::exit;
uint64_t ticksFor(float seconds) { return uint64_t(std::ceil(double(seconds)*TickRate-1e-6)); }
int cell(float x, float y) { return int(x) + Width * int(y); }
bool open(int tile) { return tile == Floor || tile == Heal || tile == Exit; }

std::vector<int> path(const int32_t* map, int w, int h, int start, int goal,
                      const int* penalty = nullptr) {
    if (start == goal) return {};
    const int size = w*h;
    std::vector<int> cost(size, std::numeric_limits<int>::max()), parent(size, -1);
    using Node = std::array<int,3>;
    std::priority_queue<Node,std::vector<Node>,std::greater<Node>> heap;
    auto heuristic = [&](int i) { return std::abs(i%w-goal%w) + std::abs(i/w-goal/w); };
    heap.push({heuristic(start),0,start});
    cost[start] = 0;
    while (!heap.empty()) {
        auto [estimate, distance, at] = heap.top();
        heap.pop();
        if (distance != cost[at]) continue;
        if (at == goal) {
            std::vector<int> result;
            while (at != start) {
                result.push_back(at);
                at = parent[at];
            }
            std::reverse(result.begin(),result.end());
            return result;
        }
        for (auto [dx,dy] : {std::pair{1,0}, {-1,0}, {0,1}, {0,-1}}) {
            int x = at%w+dx, y = at/w+dy;
            if (x < 0 || x >= w || y < 0 || y >= h) continue;
            int next = y*w+x;
            int nextCost = distance + 1 + (penalty ? penalty[next] : 0);
            if (!open(map[next]) || nextCost >= cost[next]) continue;
            parent[next] = at;
            cost[next] = nextCost;
            heap.push({nextCost + heuristic(next), nextCost, next});
        }
    }
    return {};
}

struct Workers {
    struct Slot {
        std::mutex mutex;
        std::optional<std::function<void()>> job;
        std::binary_semaphore wake{0};
        std::jthread thread;
    };
    std::array<Slot,6> slots;
    std::counting_semaphore<6> done{0};
    std::atomic<bool> stop{false}, failed{false};
    std::atomic<int> live{0};

    void start() {
        for (auto& slot : slots) {
            auto* worker = &slot;
            worker->thread = std::jthread([this,worker] {
                ++live;
                for (;;) {
                    worker->wake.acquire();
                    if (stop.load()) break;
                    std::function<void()> job;
                    {
                        std::lock_guard lock(worker->mutex);
                        job = std::move(*worker->job);
                        worker->job.reset();
                    }
                    try { job(); } catch (...) { failed.store(true); }
                    done.release();
                }
                --live;
            });
        }
        while (live.load() != 6) std::this_thread::yield();
    }
    template<class F> void run(int first, int end, F&& task, bool parallel, unsigned mask = ~0u) {
        if (!parallel) {
            for (int i=first; i<end; ++i) if (mask & (1u<<i)) task(i);
            return;
        }
        std::array<std::function<void()>,6> prepared;
        for(int i=first;i<end;++i)
            if(mask & (1u<<i)) prepared[i]=[&task,i] { task(i); };
        int count = 0;
        for (int i=first; i<end; ++i) {
            if (!(mask & (1u<<i))) continue;
            auto& slot = slots[i];
            {
                std::lock_guard lock(slot.mutex);
                slot.job.emplace(std::move(prepared[i]));
            }
            slot.wake.release();
            ++count;
        }
        while (count-- > 0) done.acquire();
        if (failed.exchange(false)) throw std::runtime_error("worker calculation failed");
    }
    ~Workers() {
        stop.store(true);
        for (auto& slot : slots) if (slot.thread.joinable()) slot.wake.release();
        for (auto& slot : slots) if (slot.thread.joinable()) slot.thread.join();
    }
};

struct Stock {
    int count, maximum;
    std::counting_semaphore<1024> permits;
    explicit Stock(int max) : count(max), maximum(max), permits(max) {}
    bool take() {
        if (!permits.try_acquire()) return false;
        --count;
        return true;
    }
    void refill() {
        if (count >= maximum) return;
        ++count;
        permits.release();
    }
};

struct Game {
    GameConfig config;
    std::mutex state;
    std::atomic<bool> stopping{false};
    Snapshot view{};
    std::array<Input,2> inputs{};
    std::array<bool,Cells> hidden{};
    std::array<float,Cells> expiry{};
    struct FurnitureSearch { int tile=-1; int ticks=0; };
    std::array<FurnitureSearch,2> searches{};
    std::array<uint64_t,6> cooldown{}, stunned{};
    std::array<int,4> goals{}, lastGoal{};
    std::array<uint64_t,4> goalVersion{}, lastGoalVersion{};
    struct Awareness {
        int mode = Patrol, observed = -1, patrolIndex = 0, target = -1, yieldGoal = -1;
        float seenX = 0, seenY = 0, headingX = 0, headingY = 0;
        uint64_t seenUntil = 0, searchUntil = 0, changeGoal = 0, motionRetry = 0, yieldUntil = 0;
        uint64_t patrolDeparture = 0, deliveredAt = 0;
        float lead = 0;
        int tacticalMap = -1, tacticalGoal = -1;
        int previousPatrol = -1, patrolDestination = -1;
        unsigned wait = 0;
    };
    std::array<Awareness,4> awareness{};
    std::mt19937 patrolRandom;
    float elapsed=0, accumulator=0, refill=0;
    uint64_t chargeTicks=0;
    bool mounted=false;
    uint64_t mountedTick=0;
    std::queue<GameEvent> events;
    std::mutex resultsMutex;
    struct Result {
        int actor, goal, mapVersion;
        uint64_t tick, goalVersion;
        std::vector<int> route;
    };
    std::queue<Result> results;
    uint64_t tickNumber=0;
    Stock ammoStock, barrierStock;
    Workers workers;

    explicit Game(GameConfig cfg) : config(cfg), ammoStock(cfg.ammoStock), barrierStock(cfg.barrierStock) {
        view.phase = Ready;
        std::fill_n(view.interactTiles,2,-1);
        view.operatorId = -1;
        view.maxHp = cfg.hp;
    }
    void start(uint32_t seed) {
        laboratory::populate(view);
        auto furniture=laboratory::furniture;
        auto recovery=laboratory::recovery;
        std::mt19937 random(seed);
        patrolRandom.seed(seed ^ 0x9e3779b9u);
        std::shuffle(furniture.begin(),furniture.end(),random);
        for (int i=0;i<config.fuses;++i) hidden[furniture[i]]=true;
        std::shuffle(recovery.begin(),recovery.begin()+4,random);
        std::shuffle(recovery.begin()+1,recovery.end(),random);
        for(int i=0;i<config.healCount;++i) view.tiles[recovery[i]]=Heal;
        for (int i=0;i<6;++i) {
            int at=i<2 ? laboratory::spawn[i] : laboratory::zombies[i-2];
            view.actors[i]={at%Width+.5f,at/Width+.5f,1,0,i<2?config.hp:config.zombieHp,
                            i<2?config.ammo:0,i<2?config.barriers:0,0,0,i<2?-1:(i-2)/2,i<2?Chase:Idle};
        }
        goals.fill(-1);
        lastGoal.fill(-1);
        view.remaining=config.time;
        view.required=config.fuses;
        view.phase=Search;
        refill=config.restock;
        if (config.parallel) workers.start();
    }
    void event(int kind,int actor,int value=0) {
        if (events.size()==512) events.pop();
        events.push({kind,actor,value});
    }
    bool clear(float x,float y) const {
        constexpr float radius=.23f;
        for(float dx : {-radius,radius}) for(float dy : {-radius,radius}) {
            float xx=x+dx, yy=y+dy;
            if(xx<0 || yy<0 || xx>=Width || yy>=Height) return false;
            int tile=view.tiles[cell(xx,yy)];
            if (!open(tile) || (tile==Exit && view.phase!=Escape)) return false;
        }
        return true;
    }
    void move(Actor& actor,float dx,float dy) const {
        auto free=[&](float x,float y) {
            if(!clear(x,y)) return false;
            for(const auto& other:view.actors) {
                if(&other==&actor || other.escaped) continue;
                float dx=x-other.x,dy=y-other.y;
                if(dx*dx+dy*dy < .46f*.46f) return false;
            }
            return true;
        };
        if(free(actor.x+dx,actor.y)) actor.x+=dx;
        if(free(actor.x,actor.y+dy)) actor.y+=dy;
    }
    bool visible(float x,float y,float xx,float yy) const {
        // Traverse every tile crossed by the segment, including both sides of a corner.
        int atX=int(x), atY=int(y), endX=int(xx), endY=int(yy);
        float dx=xx-x, dy=yy-y;
        int stepX=dx<0?-1:1, stepY=dy<0?-1:1;
        float infinity=std::numeric_limits<float>::infinity();
        float deltaX=dx==0?infinity:std::abs(1/dx);
        float deltaY=dy==0?infinity:std::abs(1/dy);
        float nextX=dx==0?infinity:(atX+(stepX>0)-x)/dx;
        float nextY=dy==0?infinity:(atY+(stepY>0)-y)/dy;
        auto transparent=[&](int col,int row) {
            int tile=view.tiles[row*Width+col];
            return open(tile) && (tile!=Exit || view.phase==Escape);
        };
        while(atX!=endX || atY!=endY) {
            if(atX==endX) nextX=infinity;
            if(atY==endY) nextY=infinity;
            if(nextX==nextY) {
                if(!transparent(atX+stepX,atY) || !transparent(atX,atY+stepY)) return false;
                atX+=stepX;
                atY+=stepY;
                nextX+=deltaX;
                nextY+=deltaY;
            } else if(nextX<nextY) {
                atX+=stepX;
                nextX+=deltaX;
            } else {
                atY+=stepY;
                nextY+=deltaY;
            }
            if(!transparent(atX,atY)) return false;
        }
        return true;
    }
    float distance(const Actor& actor,int at) const {
        return std::hypot(actor.x-(at%Width+.5f),actor.y-(at/Width+.5f));
    }
    void fire(int i) {
        auto& actor=view.actors[i];
        if(actor.ammo==0 || cooldown[i]>tickNumber) return;
        --actor.ammo;
        event(Shot,i);
        cooldown[i]=tickNumber+ticksFor(config.fireDelay);
        float nearest=config.range;
        int target=-1;
        for(int j=2;j<6;++j) {
            auto& enemy=view.actors[j];
            float dx=enemy.x-actor.x,dy=enemy.y-actor.y;
            float forward=dx*actor.fx+dy*actor.fy;
            if(forward<0 || forward>nearest || std::abs(dx*actor.fy-dy*actor.fx)>.45f ||
                !visible(actor.x,actor.y,enemy.x,enemy.y)) continue;
            if(enemy.ai==Stun) continue;
            target=j;
            nearest=forward;
        }
        if(target<0) return;
        auto& enemy=view.actors[target];
        enemy.hp=std::max(0,enemy.hp-config.damage);
        event(Hit,target,enemy.hp);
        if(enemy.hp==0) {
            enemy.ai=Stun;
            view.pathCounts[target-2]=0;
            lastGoal[target-2]=-1;
            stunned[target]=tickNumber+ticksFor(config.stunTime);
            event(Stunned,target);
        }
    }
    bool canUse(const Actor& actor,int at) const {
        if(distance(actor,at)>config.useRange) return false;
        float dx=at%Width+.5f-actor.x, dy=at/Width+.5f-actor.y;
        // Sample the approach up to, but excluding, the interactable tile.
        float enter=1.f-.5001f/std::max(.5001f,std::max(std::abs(dx),std::abs(dy)));
        return visible(actor.x,actor.y,actor.x+dx*enter,actor.y+dy*enter);
    }
    int interactionTarget(const Actor& actor) const {
        if(actor.escaped) return -1;
        int best=-1;
        float nearest=config.useRange;
        for(int at=0;at<Cells;++at) {
            int tile=view.tiles[at];
            if(tile!=Furniture && tile!=Generator && tile!=Ammo && tile!=Supply && tile!=Barrier) continue;
            float d=distance(actor,at);
            if(d>nearest || (d==nearest && best>=0) || !canUse(actor,at)) continue;
            nearest=d;
            best=at;
        }
        return best;
    }
    bool nearGenerator(int i) const {
        return !view.actors[i].escaped && std::any_of(laboratory::generatorFootprint.begin(),
            laboratory::generatorFootprint.end(),[&](int at) { return canUse(view.actors[i],at); });
    }
    void removeBarrier(int at) {
        view.tiles[at]=Floor;
        expiry[at]=0;
        ++view.mapVersion;
    }
    void finishSearches() {
        for(int i=0;i<2;++i) {
            auto& search=searches[i];
            if(search.tile<0 || view.phase>=Win || view.tiles[search.tile]!=Furniture) {
                search={};
                continue;
            }
            if(search.ticks<TickRate) continue;
            int at=search.tile;
            search={};
            view.tiles[at]=Searched;
            if(hidden[at]) {
                hidden[at]=false;
                event(Found,i,++view.fuses);
                if(view.phase==Search && view.fuses==view.required) view.phase=Gather;
            } else event(Empty,i);
        }
    }
    void interact(int i,int best) {
        auto& actor=view.actors[i];
        switch(view.tiles[best]) {
        case Barrier:
            removeBarrier(best);
            ++actor.barriers;
            event(RecoveredBarrier,i,best);
            break;
        case Ammo:
            if(ammoStock.take()) {
                actor.ammo+=config.clip;
                event(Resupply,i,config.clip);
            }
            break;
        case Supply:
            if(barrierStock.take()) {
                ++actor.barriers;
                event(Resupply,i,1);
            }
            break;
        case Generator:
            if(view.phase==Gather && nearGenerator(1-i)) {
                if(!mounted) {
                    mounted=true;
                    mountedTick=tickNumber;
                    event(Mounted,i);
                } else if(mountedTick!=tickNumber) {
                    view.operatorId=i;
                    view.phase=Power;
                }
            }
            break;
        }
    }
    void build(int i) {
        auto& actor=view.actors[i];
        if(actor.barriers==0) return;
        int x=int(actor.x), y=int(actor.y);
        if(std::abs(actor.fx)>=std::abs(actor.fy)) x+=actor.fx>=0?1:-1;
        else y+=actor.fy>=0?1:-1;
        if(x<=0 || x>=Width-1 || y<=0 || y>=Height-1) return;
        int at=y*Width+x;
        if(view.tiles[at]!=Floor) return;
        for(auto& other:view.actors) {
            if(!other.escaped && std::abs(other.x-x-.5f)<.74f && std::abs(other.y-y-.5f)<.74f) return;
        }
        view.tiles[at]=Barrier;
        expiry[at]=elapsed+config.barrierTime;
        --actor.barriers;
        ++view.mapVersion;
        event(Placed,i,at);
    }
    bool reachable(const std::array<int32_t,Cells>& grid,int from,int to) const {
        return open(grid[to]) && (from==to || !path(grid.data(),Width,Height,from,to).empty());
    }
    int patrolGoal(int j,int start,int around,const std::array<int32_t,Cells>& grid) {
        auto& memory=awareness[j];
        if(memory.mode==Patrol) {
            using laboratory::at;
            constexpr int waypoints[4][5]{
                {at(9,8),at(7,12),at(5,21),at(8,26),at(12,12)},
                {at(21,8),at(19,12),at(15,17),at(22,22),at(27,12)},
                {at(36,8),at(35,12),at(33,17),at(35,22),at(37,26)},
                {at(42,13),at(39,6),at(41,22),at(42,27),at(36,22)}
            };
            for(int i=0;i<5;++i) {
                int next=waypoints[j][memory.patrolIndex++ % 5];
                if(next!=start && next!=memory.previousPatrol && reachable(grid,start,next)) return next;
            }
        }
        if(memory.mode==Searching) {
            int best=-1, bestDistance=9;
            for(int next:laboratory::chokes) {
                int distance=std::abs(next%Width-around%Width)+std::abs(next/Width-around/Width);
                if(next==start || next==memory.previousPatrol || distance>=bestDistance ||
                   !reachable(grid,start,next)) continue;
                best=next;
                bestDistance=distance;
            }
            if(best>=0) return best;
        }
        std::uniform_int_distribution<int> offset(-4,4);
        for(int attempt=0;attempt<20;++attempt) {
            int x=around%Width+offset(patrolRandom), y=around/Width+offset(patrolRandom);
            if(x<0 || x>=Width || y<0 || y>=Height) continue;
            int next=y*Width+x;
            if(next!=start && next!=memory.previousPatrol && reachable(grid,start,next)) return next;
        }
        return start;
    }
    int persistentGoal(int j,int start,const Actor& player,const std::array<int32_t,Cells>& grid) {
        auto& memory=awareness[j];
        const bool deliver=memory.observed<0 || tickNumber>=memory.deliveredAt+ticksFor(config.targetPeriod);
        if(deliver) {
            float dx=player.x-memory.seenX, dy=player.y-memory.seenY;
            float length=std::hypot(dx,dy);
            bool moving=memory.observed>=0 && length>.01f;
            memory.headingX=moving?dx/length:0;
            memory.headingY=moving?dy/length:0;
            memory.lead=moving?std::clamp(length*TickRate*.7f/float(tickNumber-memory.deliveredAt),2.f,3.f):0;
            memory.observed=cell(player.x,player.y);
            memory.seenX=player.x;
            memory.seenY=player.y;
            memory.deliveredAt=tickNumber;
        }
        memory.mode=Chase;
        int direct=memory.observed;
        if(j!=1 && j!=3) return direct;
        if(deliver || memory.tacticalMap!=view.mapVersion) {
            memory.tacticalMap=view.mapVersion;
            memory.tacticalGoal=direct;
            if(memory.lead>0) {
                // The blocker looks beyond the interception point for an exit from the current corridor.
                float lead=memory.lead+(j==3?1.5f:0.f);
                float aheadX=memory.seenX+memory.headingX*lead;
                float aheadY=memory.seenY+memory.headingY*lead;
                float best= j==1 ? 2.5f : 5.f;
                for(int at:laboratory::chokes) {
                    float dx=at%Width+.5f-memory.seenX,dy=at/Width+.5f-memory.seenY;
                    float score=std::hypot(at%Width+.5f-aheadX,at/Width+.5f-aheadY);
                    if(at==start || score>=best || dx*memory.headingX+dy*memory.headingY<1 ||
                       !reachable(grid,start,at)) continue;
                    best=score;
                    memory.tacticalGoal=at;
                }
                if(j==1 && memory.tacticalGoal==direct && aheadX>=0 && aheadX<Width && aheadY>=0 && aheadY<Height) {
                    int at=cell(aheadX,aheadY);
                    if(reachable(grid,start,at)) memory.tacticalGoal=at;
                }
            }
        }
        return start==memory.tacticalGoal?direct:memory.tacticalGoal;
    }
    int updateGoal(int j,int target,bool forced,const std::array<int32_t,Cells>& grid) {
        auto& enemy=view.actors[j+2];
        const auto& player=view.actors[target];
        auto& memory=awareness[j];
        int start=cell(enemy.x,enemy.y), goal=goals[j];
        if(memory.target!=target) {
            memory=Awareness{};
            memory.target=target;
            goal=-1;
        }
        if(config.persistentChase) {
            goal=persistentGoal(j,start,player,grid);
            if(memory.yieldGoal>=0 && tickNumber<memory.yieldUntil && open(grid[memory.yieldGoal]) &&
               (start!=memory.yieldGoal || distance(enemy,start)>.02f)) return memory.yieldGoal;
            memory.yieldGoal=-1;
            return goal;
        }
        float separation=std::hypot(player.x-enemy.x,player.y-enemy.y);
        bool observed=separation<=(memory.mode==Chase?config.retainRange:config.detectRange) &&
            visible(enemy.x,enemy.y,player.x,player.y);
        if(observed) {
            if(memory.observed>=0 && tickNumber<=memory.seenUntil) {
                float dx=player.x-memory.seenX, dy=player.y-memory.seenY;
                float length=std::hypot(dx,dy);
                if(length>.001f) { memory.headingX=dx/length; memory.headingY=dy/length; }
            } else { memory.headingX=0; memory.headingY=0; }
            memory.seenX=player.x;
            memory.seenY=player.y;
            memory.observed=cell(player.x,player.y);
            memory.seenUntil=tickNumber+ticksFor(config.sightMemory);
        }
        int modeBefore=memory.mode;
        if(forced || observed || (memory.mode==Chase && memory.observed>=0 && tickNumber<=memory.seenUntil)) {
            memory.mode=Chase;
            memory.patrolDestination=-1;
            memory.patrolDeparture=0;
            int direct=(forced || observed)?cell(player.x,player.y):memory.observed;
            goal=direct;
            if(j==1 && observed) {
                if(tickNumber>=memory.changeGoal || modeBefore!=Chase || goal!=lastDirect[j] ||
                   lastPredictionMap[j]!=view.mapVersion) {
                    prediction[j]=-1;
                    for(int lead:{3,2}) {
                        int x=int(std::floor(memory.seenX+memory.headingX*lead));
                        int y=int(std::floor(memory.seenY+memory.headingY*lead));
                        if(x<0 || x>=Width || y<0 || y>=Height) continue;
                        int ahead=y*Width+x;
                        if(ahead!=direct && reachable(grid,start,ahead)) { prediction[j]=ahead; break; }
                    }
                    lastDirect[j]=direct;
                    lastPredictionMap[j]=view.mapVersion;
                    memory.changeGoal=tickNumber+ticksFor(config.targetPeriod);
                }
                if(prediction[j]>=0) goal=prediction[j];
            }
        } else {
            if(memory.mode==Chase && memory.observed>=0) {
                memory.mode=Searching;
                memory.searchUntil=tickNumber+ticksFor(config.searchTime);
            }
            if(memory.mode!=Searching || tickNumber>=memory.searchUntil) memory.mode=Patrol;
            goal=memory.patrolDestination;
            bool atGoal=start==goal && distance(enemy,start)<.02f;
            if(atGoal && memory.patrolDeparture==0) memory.patrolDeparture=tickNumber+ticksFor(.6f);
            if(goal<0 || modeBefore!=memory.mode || !open(grid[goal]) ||
               (atGoal && tickNumber>=memory.patrolDeparture) ||
               (lastMap[j]!=view.mapVersion && !reachable(grid,start,goal))) {
                int around=memory.mode==Searching?memory.observed:start;
                memory.previousPatrol=goal;
                goal=patrolGoal(j,start,around,grid);
                memory.patrolDestination=goal;
                memory.patrolDeparture=0;
            }
        }
        if(memory.yieldGoal>=0 && tickNumber<memory.yieldUntil && open(grid[memory.yieldGoal])) {
            if(start!=memory.yieldGoal || distance(enemy,start)>.02f) return memory.yieldGoal;
        }
        memory.yieldGoal=-1;
        return goal;
    }
    std::array<int,4> prediction{-1,-1,-1,-1}, lastDirect{-1,-1,-1,-1}, lastPredictionMap{};
    bool commitRoute(const Result& result,int start) {
        int j=result.actor;
        if(result.mapVersion!=view.mapVersion || result.goal!=goals[j] || result.tick!=tickNumber ||
           result.goalVersion!=goalVersion[j] || cell(view.actors[j+2].x,view.actors[j+2].y)!=start)
            return false;
        lastGoal[j]=result.goal;
        lastGoalVersion[j]=result.goalVersion;
        lastMap[j]=result.mapVersion;
        lastStart[j]=start;
        view.pathCounts[j]=int(result.route.size());
        std::copy(result.route.begin(),result.route.end(),view.paths+j*Cells);
        return true;
    }
    void tick() {
        ++tickNumber;
        struct Motion { float facingX,facingY,x,y; };
        std::array<Motion,2> motions{};
        std::array<Input,2> commands;
        std::array<Actor,2> previous;
        {
            std::lock_guard lock(state);
            if(view.phase< Search || view.phase>=Win) return;
            elapsed=float(double(tickNumber)/TickRate);
            view.remaining=std::max(0.f,config.time-elapsed);
            if(view.remaining<=0) { view.phase=Lose; searches={}; return; }
            commands=inputs;
            std::copy_n(view.actors,2,previous.begin());
            for(auto& input:inputs) input.pressed=0;
        }
        workers.run(0,2,[&](int i) {
            float x=float(commands[i].x),y=float(commands[i].y);
            float norm=std::max(1.f,std::hypot(x,y));
            float dx=x/norm, dy=y/norm;
            motions[i]={dx,dy,previous[i].x+dx*config.speed*Step,previous[i].y+dy*config.speed*Step};
        },config.parallel!=0);
        std::array<int32_t,Cells> grid;
        std::array<int,4> starts{}, destinations{};
        std::array<std::array<int,Cells>,4> penalties{};
        unsigned active=0;
        int version;
        {
            std::lock_guard lock(state);
            if(elapsed>=refill) {
                ammoStock.refill();
                barrierStock.refill();
                refill+=config.restock;
            }
            for(int at=0;at<Cells;++at)
                if(view.tiles[at]==Barrier && elapsed>=expiry[at]) removeBarrier(at);
            std::array<int,2> instant{-1,-1};
            std::array<bool,2> builds{};
            for(int i=0;i<2;++i) {
                auto& actor=view.actors[i];
                auto& search=searches[i];
                if(actor.escaped || view.operatorId==i) { search={}; continue; }
                if(!(commands[i].held & Use) || (search.tile>=0 &&
                   (view.tiles[search.tile]!=Furniture || !canUse(actor,search.tile)))) search={};
                int target=(commands[i].pressed & Use)?interactionTarget(actor):-1;
                if(search.tile<0 && target>=0 && view.tiles[target]==Furniture && (commands[i].held & Use))
                    search.tile=target;
                if(search.tile>=0) { ++search.ticks; continue; }
                if(target>=0 && view.tiles[target]!=Furniture) instant[i]=target;
                auto [dx,dy,x,y]=motions[i];
                if(dx!=0 || dy!=0) {
                    actor.fx=dx;
                    actor.fy=dy;
                    move(actor,x-actor.x,y-actor.y);
                }
                int at=cell(actor.x,actor.y);
                if(view.tiles[at]==Heal) {
                    ++actor.heals;
                    view.tiles[at]=Floor;
                }
                if(view.phase==Escape && at==Door) {
                    actor.escaped=1;
                    event(Escaped,i);
                    continue;
                }
                if(commands[i].held & Shoot) fire(i);
                if((commands[i].pressed & Recover) && actor.heals>0 && actor.hp<config.hp) {
                    --actor.heals;
                    actor.hp=std::min(config.hp,actor.hp+config.heal);
                    event(Healed,i,actor.hp);
                }
                builds[i]=(commands[i].pressed & Build)!=0;
            }
            for(int i=0;i<2;++i) {
                int target=instant[i];
                if(target>=0 && !view.actors[i].escaped && canUse(view.actors[i],target)) interact(i,target);
            }
            for(int i=0;i<2;++i) {
                if(builds[i] && view.operatorId!=i) build(i);
            }
            if(view.actors[0].escaped && view.actors[1].escaped) { view.phase=Win; return; }
            if(view.phase==Power && (commands[view.operatorId].held & Use)) {
                ++chargeTicks;
                view.progress=std::min(1.f,float(double(chargeTicks)/(TickRate*double(config.powerTime))));
                if(chargeTicks>=ticksFor(config.powerTime)) {
                    view.progress=1;
                    view.operatorId=-1;
                    view.phase=Escape;
                    ++view.mapVersion;
                    event(Powered,-1);
                }
            }
            if(tickNumber<=ticksFor(config.graceTime)) { finishSearches(); return; }
            std::copy_n(view.tiles,Cells,grid.begin());
            if(view.phase!=Escape) grid[Door]=Wall;
            version=view.mapVersion;
            bool forced=view.phase==Power || view.actors[0].escaped || view.actors[1].escaped;
            for(int j=0;j<4;++j) {
                auto& enemy=view.actors[j+2];
                int target=view.phase==Power?1-view.operatorId:j/2;
                if(view.actors[target].escaped) target=1-target;
                enemy.target=target;
                if(enemy.ai==Stun && tickNumber<stunned[j+2]) {
                    view.paths[(j+1)*Cells-1]=0;
                    continue;
                }
                if(enemy.ai==Stun) {
                    enemy.hp=config.zombieHp;
                    enemy.ai=Patrol;
                    awareness[j]=Awareness{};
                }
                starts[j]=cell(enemy.x,enemy.y);
                destinations[j]=updateGoal(j,target,forced,grid);
                if(goals[j]!=destinations[j]) ++goalVersion[j];
                goals[j]=destinations[j];
                view.paths[(j+1)*Cells-1]=goals[j]+1;
                for(int other=0;other<4;++other) {
                    if(other==j) continue;
                    const auto& actor=view.actors[other+2];
                    penalties[j][cell(actor.x,actor.y)]+=j==2?10:4;
                    for(int k=0;k<std::min(7,view.pathCounts[other]);++k)
                        penalties[j][view.paths[other*Cells+k]]+=j==2?5:1;
                }
                auto& memory=awareness[j];
                bool congestionRetry=memory.wait>=20 && tickNumber>=memory.motionRetry;
                if(congestionRetry) memory.motionRetry=tickNumber+15;
                if(lastGoal[j]!=goals[j] || lastGoalVersion[j]!=goalVersion[j] || lastMap[j]!=version ||
                   lastStart[j]!=starts[j] || congestionRetry) active |= 1u<<(j+2);
            }
        }
        const auto& costs=penalties;
        const auto& walkable=grid;
        workers.run(2,6,[&](int i) {
            int j=i-2;
            auto route=path(walkable.data(),Width,Height,starts[j],destinations[j],j==0?nullptr:costs[j].data());
            if(j==2 && !route.empty()) {
                auto shortest=path(walkable.data(),Width,Height,starts[j],destinations[j]);
                if(route.size()>shortest.size()+std::max(size_t{4},shortest.size()/3))
                    route=std::move(shortest);
            }
            std::lock_guard lock(resultsMutex);
            results.push({j,destinations[j],version,tickNumber,goalVersion[j],std::move(route)});
        },config.parallel!=0,active);
        std::queue<Result> completed;
        {
            std::lock_guard lock(resultsMutex);
            completed.swap(results);
        }
        std::lock_guard lock(state);
        while(!completed.empty()) {
            auto& result=completed.front();
            commitRoute(result,starts[result.actor]);
            completed.pop();
        }
        std::array<int,4> order{0,1,2,3};
        std::stable_sort(order.begin(),order.end(),[&](int a,int b) {
            if(awareness[a].wait!=awareness[b].wait) return awareness[a].wait>awareness[b].wait;
            return (a+tickNumber/TickRate)%4 < (b+tickNumber/TickRate)%4;
        });
        for(int j:order) {
            auto& enemy=view.actors[j+2];
            if(enemy.ai==Stun) continue;
            auto& memory=awareness[j];
            int victim=-1;
            for(int i=0;i<2;++i) {
                auto& candidate=view.actors[i];
                if(!candidate.escaped && std::hypot(candidate.x-enemy.x,candidate.y-enemy.y)<=config.biteRange &&
                    visible(enemy.x,enemy.y,candidate.x,candidate.y)) { victim=i; break; }
            }
            if(victim>=0) {
                memory.wait=0;
                enemy.ai=Attack;
                if(cooldown[j+2]<=tickNumber) {
                    cooldown[j+2]=tickNumber+ticksFor(config.biteDelay);
                    auto& player=view.actors[victim];
                    player.hp=std::max(0,player.hp-config.bite);
                    searches[victim]={};
                    event(Hit,victim,player.hp);
                    if(player.hp==0) { view.phase=Lose; break; }
                }
                continue;
            }
            int count=view.pathCounts[j];
            if(count==0 && starts[j]!=goals[j]) { enemy.ai=Blocked; continue; }
            enemy.ai=memory.yieldGoal>=0 ? Blocked : memory.mode;
            // Center along the orthogonal axis before turning through a doorway.
            int current=cell(enemy.x,enemy.y);
            int next=count?view.paths[j*Cells]:goals[j];
            float dx=next%Width+.5f-enemy.x, dy=next/Width+.5f-enemy.y;
            if(next%Width!=current%Width && std::abs(dy)>.001f) dx=0;
            if(next/Width!=current/Width && std::abs(dx)>.001f) dy=0;
            float length=std::hypot(dx,dy);
            if(length>0) {
                float speed=config.patrolSpeed;
                if(memory.mode==Chase)
                    speed=(view.phase==Power || view.actors[0].escaped || view.actors[1].escaped)
                        ? config.powerChaseSpeed : config.zombieSpeed;
                float ratio=std::min(1.f,speed*Step/length);
                float x=enemy.x, y=enemy.y;
                move(enemy,dx*ratio,dy*ratio);
                if(enemy.x!=x || enemy.y!=y) { memory.wait=0; continue; }
                if(++memory.wait>=20) enemy.ai=Blocked;
                // In a head-on conflict, one zombie backs up toward a junction.
                if(memory.wait<30 || memory.yieldGoal>=0) continue;
                for(int other=0;other<4;++other) {
                    if(other==j || view.pathCounts[other]==0) continue;
                    const auto& peer=view.actors[other+2];
                    if(std::hypot(peer.x-x,peer.y-y)>.9f) continue;
                    int peerNext=view.paths[other*Cells];
                    if(peerNext!=current && peerNext!=next) continue;
                    if(j<other && awareness[other].yieldGoal<0) continue;
                    if(awareness[other].yieldGoal>=0) continue;
                    // Find the nearest fork on this side of the contested step.
                    auto retreatGrid=grid;
                    if(next!=current) retreatGrid[next]=Wall;
                    int bestLength=Cells;
                    for(int col=std::max(1,current%Width-4);col<=std::min(Width-2,current%Width+4);++col)
                    for(int row=std::max(1,current/Width-4);row<=std::min(Height-2,current/Width+4);++row) {
                        int at=row*Width+col;
                        if(!open(retreatGrid[at]) || at==current) continue;
                        int exits=0;
                        for(int offset:{-1,1,-Width,Width}) exits+=open(retreatGrid[at+offset]);
                        if(exits<3) continue;
                        auto retreat=path(retreatGrid.data(),Width,Height,current,at);
                        if(retreat.empty() || int(retreat.size())+1>=bestLength) continue;
                        for(int offset:{-1,1,-Width,Width}) {
                            int siding=at+offset;
                            if(!open(retreatGrid[siding]) || siding==current ||
                               (retreat.size()>1 && siding==retreat[retreat.size()-2])) continue;
                            memory.yieldGoal=siding;
                            bestLength=int(retreat.size())+1;
                            break;
                        }
                    }
                    if(memory.yieldGoal>=0) memory.yieldUntil=tickNumber+ticksFor(6);
                    break;
                }
            }
        }
        finishSearches();
    }
    std::array<int,4> lastMap{}, lastStart{};
};

// API entry points serialize lifetime and Tick. Workers never acquire this mutex.
std::mutex lifecycle;
std::unique_ptr<Game> game;

bool valid(const GameConfig& c) {
    if(!std::isfinite(c.graceTime) || c.graceTime<0 || c.graceTime>3600) return false;
    for(float v:{c.time,c.powerTime,c.speed,c.fireDelay,c.range,c.zombieSpeed,c.biteDelay,
                 c.stunTime,c.barrierTime,c.restock,c.targetPeriod,c.biteRange,c.useRange,
                 c.patrolSpeed,c.powerChaseSpeed,c.detectRange,c.retainRange,c.sightMemory,c.searchTime})
        if(!std::isfinite(v) || v<=0 || v>3600) return false;
    return c.speed<=20 && c.zombieSpeed<=20 && c.patrolSpeed<=20 && c.powerChaseSpeed<=20 &&
           c.retainRange>=c.detectRange && c.hp>0 && c.hp<=100000 && c.zombieHp>0 &&
           c.zombieHp<=100000 && c.damage>0 && c.damage<=100000 && c.bite>0 && c.bite<=100000 &&
           c.heal>=0 && c.heal<=100000 && c.ammo>=0 && c.ammo<=100000 && c.clip>0 && c.clip<=1000 &&
           c.barriers>=0 && c.barriers<=1000 && c.healCount>=0 && c.healCount<=25 &&
           c.ammoStock>=0 && c.ammoStock<=1024 && c.barrierStock>=0 && c.barrierStock<=1024 &&
           (c.persistentChase==0 || c.persistentChase==1) && c.fuses>0 && c.fuses<=15 && (c.parallel==0 || c.parallel==1);
}
}

int InitializeGame(const GameConfig* config,int bytes) {
    constexpr int legacySize=offsetof(GameConfig,patrolSpeed);
    GameConfig settings;
    if(config) {
        if(bytes!=sizeof(GameConfig) && bytes!=legacySize && bytes!=offsetof(GameConfig,persistentChase)) return 0;
        std::memcpy(&settings,config,bytes);
        if(bytes==legacySize) settings.patrolSpeed=settings.zombieSpeed*.5f;
        if(bytes!=sizeof(GameConfig)) settings.persistentChase=0;
        if(!valid(settings)) return 0;
    }
    try {
        auto next=std::make_unique<Game>(settings);
        {
            std::lock_guard lock(lifecycle);
            game.swap(next);
        }
        return 1;
    } catch(...) { return 0; }
}
int StartGame(uint32_t seed) {
    std::lock_guard lock(lifecycle);
    if(!game || game->view.phase!=Ready || game->stopping) return 0;
    try { game->start(seed); return 1; }
    catch(...) { game->stopping=true; return 0; }
}
int SubmitPlayerInput(int player,const Input* input) {
    std::lock_guard lock(lifecycle);
    if(!game || !input || player<0 || player>=2 || game->stopping) return 0;
    std::lock_guard state(game->state);
    auto& target=game->inputs[player];
    target.x=std::clamp(input->x,-1,1);
    target.y=std::clamp(input->y,-1,1);
    target.held=input->held & 15;
    target.pressed|=input->pressed & 15;
    return 1;
}
int UpdateGame(float elapsed) {
    std::lock_guard lock(lifecycle);
    if(!game || game->stopping || !std::isfinite(elapsed) || elapsed<0) return 0;
    try {
        game->accumulator+=std::min(elapsed,.25f);
        while(game->accumulator>=Step) {
            game->accumulator-=Step;
            game->tick();
        }
        return 1;
    } catch(...) { game->stopping=true; return 0; }
}
int GetGameSnapshot(Snapshot* output,int bytes) {
    std::lock_guard lock(lifecycle);
    if(!game || !output || (bytes!=sizeof(Snapshot) && bytes!=offsetof(Snapshot,interactTiles))) return 0;
    std::lock_guard state(game->state);
    auto snapshot=game->view;
    snapshot.ammoStock=game->ammoStock.count;
    snapshot.barrierStock=game->barrierStock.count;
    snapshot.workers=game->workers.live.load();
    snapshot.fusesMounted=game->mounted;
    if(bytes==sizeof(Snapshot) && snapshot.phase>=Search && snapshot.phase<Win) {
        for(int i=0;i<2;++i) {
            const auto& search=game->searches[i];
            snapshot.interactTiles[i]=search.tile>=0?search.tile:game->interactionTarget(snapshot.actors[i]);
            snapshot.generatorNearby[i]=game->nearGenerator(i);
            snapshot.searchProgress[i]=float(search.ticks)/TickRate;
        }
    }
    std::memcpy(output,&snapshot,bytes);
    return 1;
}
int PollGameEvents(GameEvent* output,int capacity) {
    std::lock_guard lock(lifecycle);
    if(!game || !output || capacity<1) return 0;
    std::lock_guard state(game->state);
    int count=0;
    while(count<capacity && !game->events.empty()) {
        output[count++]=game->events.front();
        game->events.pop();
    }
    return count;
}
void RequestStopGame() {
    std::unique_ptr<Game> retired;
    {
        std::lock_guard lock(lifecycle);
        if(game) game->stopping=true;
        retired.swap(game);
    }
}
void ShutdownGame() { RequestStopGame(); }
int FindGridPath(const int32_t* grid,int width,int height,int start,int goal,int32_t* output,int capacity) {
    if(!grid || width<1 || height<1 || width>256 || height>256 || start<0 || goal<0 ||
       start>=width*height || goal>=width*height || !output || capacity<0) return -1;
    if(!open(grid[start]) || !open(grid[goal])) return -1;
    try {
        auto route=path(grid,width,height,start,goal);
        if((route.empty() && start!=goal) || int(route.size())>capacity) return -1;
        std::copy(route.begin(),route.end(),output);
        return int(route.size());
    } catch(...) { return -1; }
}
