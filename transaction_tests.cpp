#include "game.cpp"
#include <iostream>

int main() {
    GameConfig config;
    config.parallel=0;
    config.graceTime=0;
    Game fixture(config);
    fixture.start(42);
    using laboratory::at;

    auto place=[](Actor& actor,int tile) {
        actor.x=tile%Width+.5f;
        actor.y=tile/Width+.5f;
    };
    place(fixture.view.actors[0],at(7,11));
    fixture.view.actors[0].fx=0;
    fixture.view.actors[0].fy=-1;
    fixture.build(0);
    fixture.tick();
    const int start=cell(fixture.view.actors[2].x,fixture.view.actors[2].y);
    const int choke=at(7,10);
    Game::Result old{0,fixture.goals[0],fixture.view.mapVersion,fixture.tickNumber,
                     fixture.goalVersion[0],{at(7,9)}};
    fixture.interact(0,choke);
    if(fixture.commitRoute(old,start)) {
        std::cerr<<"pre-recovery route was accepted after the map version changed\n";
        return 1;
    }
    old.mapVersion=fixture.view.mapVersion;
    if(!fixture.commitRoute(old,start)) {
        std::cerr<<"matching route was rejected\n";
        return 1;
    }

    // Hit a player on tick 60 of a search, then verify an uninterrupted retry.
    Game search(config);
    search.start(42);
    const int furniture=at(4,4);
    place(search.view.actors[0],at(3,4));
    place(search.view.actors[2],at(3,5));
    search.hidden[furniture]=true;
    search.cooldown[2]=TickRate;
    search.inputs[0]={0,0,Use,Use};
    for(int i=0;i<TickRate;++i) search.tick();
    if(search.view.actors[0].hp!=90 || search.view.tiles[furniture]!=Furniture ||
       search.searches[0].ticks!=0 || search.view.fuses!=0) {
        std::cerr<<"bite on completion tick must cancel search\n";
        return 1;
    }
    search.inputs[0]={0,0,Use,Use};
    for(int i=0;i<TickRate;++i) search.tick();
    if(search.view.tiles[furniture]!=Searched || search.view.fuses!=1) {
        std::cerr<<"retry after a bite must award one fuse\n";
        return 1;
    }
    Game tactics(config);
    tactics.start(42);
    std::array<int32_t,Cells> grid;
    std::copy_n(tactics.view.tiles,Cells,grid.begin());
    place(tactics.view.actors[0],at(7,6));
    const int from=at(8,13);
    tactics.tickNumber=1;
    if(tactics.persistentGoal(0,from,tactics.view.actors[0],grid)!=at(7,6) ||
       tactics.visible(8.5f,13.5f,7.5f,6.5f) ||
       !tactics.reachable(grid,from,at(7,6))) {
        std::cerr<<"chaser must pursue a reachable player through an occluding wall\n";
        return 1;
    }
    for(int j:{1,3}) tactics.persistentGoal(j,from,tactics.view.actors[0],grid);
    place(tactics.view.actors[0],at(7,8));
    tactics.tickNumber=30;
    if(tactics.persistentGoal(0,from,tactics.view.actors[0],grid)!=at(7,6)) {
        std::cerr<<"chaser received player coordinates ahead of the delivery period\n";
        return 1;
    }
    tactics.tickNumber=31;
    for(int j:{1,3}) {
        if(tactics.persistentGoal(j,from,tactics.view.actors[0],grid)!=at(7,10)) {
            std::cerr<<"interceptor and blocker must use the predicted doorway\n";
            return 1;
        }
    }
    tactics.tickNumber=61;
    if(tactics.persistentGoal(3,from,tactics.view.actors[0],grid)!=at(7,8)) {
        std::cerr<<"blocker must reevaluate when the player stops\n";
        return 1;
    }

    Game flank(config);
    flank.start(42);
    std::fill_n(flank.view.tiles,Cells,Wall);
    for(int x=10;x<=16;++x) {
        flank.view.tiles[at(x,5)]=Floor;
        flank.view.tiles[at(x,7)]=Floor;
        flank.view.paths[x-10]=at(x,5);
    }
    flank.view.tiles[at(10,6)]=flank.view.tiles[at(16,6)]=Floor;
    flank.view.pathCounts[0]=7;
    place(flank.view.actors[0],at(15,5));
    place(flank.view.actors[1],at(16,6));
    place(flank.view.actors[2],at(10,5));
    place(flank.view.actors[3],at(13,5));
    place(flank.view.actors[4],at(10,6));
    place(flank.view.actors[5],at(14,5));
    flank.tick();
    if(flank.view.pathCounts[2]==0 || flank.view.paths[2*Cells]!=at(10,7)) {
        std::cerr<<"flanker must choose the unreserved corridor\n";
        return 1;
    }
    std::cout<<"PASS stale result rejected after recovery bite cancels furniture completion, and pursuit roles choose valid routes\n";
}
