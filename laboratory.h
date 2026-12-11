#pragma once
#include "game.h"
#include <array>
#include <algorithm>

namespace laboratory {
constexpr int at(int x,int y) { return x+y*Width; }
constexpr std::array spawn{at(22,31),at(25,31)};
constexpr std::array zombies{at(7,8),at(22,8),at(37,8),at(42,19)};
constexpr int generator=at(43,31), exit=at(24,35), ammo=at(5,32), supply=at(11,32);
constexpr std::array generatorFootprint{generator,generator+1};
constexpr int generatorExtension=0x200, decorShift=12;
enum Prop { LabBench=1, Chair, Shelf, Medicine, Cabinet, Computer, Desk, Files,
    Bed, Cart, Controls, Crate, WoodenCrate, Battery, Pipe, Toolbox };
struct Decoration { int tile; Prop prop; };
constexpr Decoration decorations[]{
    {at(3,2),LabBench}, {at(3,3),Chair}, {at(6,2),Shelf}, {at(9,2),Medicine}, {at(12,2),Cabinet},
    {at(17,2),Computer}, {at(17,3),Chair}, {at(20,2),Desk}, {at(25,2),Files}, {at(29,2),Shelf},
    {at(34,2),Bed}, {at(36,2),Cart}, {at(39,2),Medicine}, {at(41,2),Controls}, {at(44,2),Chair},
    {at(3,25),Crate}, {at(4,25),WoodenCrate}, {at(9,25),Cabinet}, {at(13,25),Crate},
    {at(34,33),Toolbox}, {at(36,33),Battery}, {at(38,33),Controls}, {at(40,33),Cabinet}, {at(46,25),Pipe}
};
constexpr std::array furniture{at(4,4),at(9,4),at(11,7), at(18,4),at(24,4),at(28,7),
    at(35,4),at(40,4),at(43,7), at(4,27),at(8,28),at(12,27), at(35,27),at(40,27),at(44,28)};
constexpr std::array display{3,4,3,1,2,1, 5,6,4, 7,2,7, 8,3,8};
constexpr std::array chokes{at(7,10),at(12,10),at(19,10),at(27,10),at(35,10),at(42,10),
    at(6,24),at(12,24),at(35,24),at(41,24),at(15,30),at(32,30)};
constexpr std::array recovery{at(36,7),at(39,8),at(44,3),at(34,8),at(5,6),at(11,3),
    at(23,3),at(29,5),at(8,13),at(16,13),at(31,13),at(38,13),at(5,18),at(42,18),
    at(8,22),at(12,22),at(16,22),at(30,22),at(37,22),at(8,32),at(13,31),
    at(34,32),at(44,32),at(22,27),at(26,33)};

inline void populate(Snapshot& view) {
    std::fill_n(view.tiles,Cells,Wall);
    auto carve=[&](int left,int top,int right,int bottom,int room=0) {
        for(int y=top;y<=bottom;++y) for(int x=left;x<=right;++x) {
            view.tiles[at(x,y)]=Floor;
            view.appearance[at(x,y)]=room;
        }
    };
    carve(2,2,13,9,1);
    carve(16,2,30,9,2);
    carve(33,2,45,9,3);
    carve(14,5,15,5);
    carve(31,6,32,6);
    for(int x:{7,12,19,27,35,42}) carve(x,10,x,11);
    carve(5,12,42,14);
    carve(5,15,6,20);
    carve(41,15,42,20);
    carve(7,17,40,18);
    carve(23,15,24,16);
    carve(23,19,24,20);
    carve(14,15,15,16);
    carve(32,19,33,20);
    carve(5,21,42,23);
    carve(21,23,26,34);
    carve(2,25,14,33,4);
    carve(33,25,45,33,5);
    for(int x:{6,12,35,41}) carve(x,24,x,24);
    carve(15,30,20,30);
    carve(27,30,32,30);
    for(int tile:{at(6,28),at(6,29),at(6,30),at(10,28),at(10,29),at(10,30)}) view.tiles[tile]=Rack;
    for(unsigned i=0;i<furniture.size();++i) {
        int tile=furniture[i];
        view.tiles[tile]=Furniture;
        view.appearance[tile]|=display[i]<<4;
    }
    for(int tile:chokes) view.appearance[tile]|=0x100;
    for(auto [tile,prop]:decorations) {
        if(prop!=Pipe) view.tiles[tile]=Decor;
        view.appearance[tile]|=prop<<decorShift;
    }
    for(int tile:generatorFootprint) view.tiles[tile]=Generator;
    view.appearance[generator+1]|=generatorExtension;
    view.tiles[exit]=Exit;
    view.tiles[ammo]=Ammo;
    view.tiles[supply]=Supply;
}
}
