#pragma once
#include <cstdint>
#if defined(_WIN32) && defined(Deadlock_EXPORTS)
#define API extern "C" __declspec(dllexport)
#elif defined(_WIN32)
#define API extern "C" __declspec(dllimport)
#else
#define API extern "C" __attribute__((visibility("default")))
#endif

constexpr int Width = 48, Height = 36, Cells = Width * Height, TickRate = 60;
enum Tile : int32_t { Floor, Wall, Furniture, Searched, Generator, Exit, Ammo, Supply, Heal, Barrier, Rack, Decor };
enum Phase : int32_t { Ready, Search, Gather, Power, Escape, Win, Lose };
enum Ai : int32_t { Chase, Attack, Blocked, Stun, Patrol, Searching, Idle = Patrol };
enum Action : int32_t { Shoot = 1, Use = 2, Recover = 4, Build = 8 };
enum EventType : int32_t { Found = 1, Empty, Powered, Shot, Hit, Healed, Resupply, Escaped, Placed, Stunned, Mounted, RecoveredBarrier };

struct GameConfig {
    float time = 240, powerTime = 30, speed = 4, fireDelay = .5f, range = 6,
          zombieSpeed = 2.8f, biteDelay = 1.5f, stunTime = 10, barrierTime = 15,
          restock = 20, targetPeriod = .5f, biteRange = 1.05f, useRange = 1.45f, graceTime = 5;
    int32_t hp = 100, damage = 25, ammo = 8, barriers = 2, heal = 30,
            healCount = 4, zombieHp = 100, bite = 10, ammoStock = 3,
            clip = 8, barrierStock = 4, fuses = 4, parallel = 1;
    float patrolSpeed = 1.2f, powerChaseSpeed = 3.2f, detectRange = 8,
          retainRange = 12, sightMemory = 4, searchTime = 6;
    int32_t persistentChase = 1;
};
struct Input { int32_t x, y, held, pressed; };
struct Actor {
    float x, y, fx, fy;
    int32_t hp, ammo, barriers, heals, escaped, target, ai;
};
struct Snapshot {
    int32_t phase, fuses, required, operatorId, mapVersion, ammoStock, barrierStock, workers, maxHp;
    float remaining, progress;
    Actor actors[6];
    // The last slot of each path stores goal + 1 (zero when inactive).
    int32_t tiles[Cells], pathCounts[4], paths[4 * Cells], appearance[Cells];
    int32_t interactTiles[2], generatorNearby[2], fusesMounted;
    float searchProgress[2];
};
struct GameEvent { int32_t kind, actor, value; };
static_assert(sizeof(GameConfig) == 136 && sizeof(Input) == 16 && sizeof(Actor) == 44);
static_assert(sizeof(Snapshot) == 41824 && sizeof(GameEvent) == 12);

API int InitializeGame(const GameConfig* config, int bytes);
API int StartGame(uint32_t seed);
API int SubmitPlayerInput(int player, const Input* input);
API int UpdateGame(float elapsed);
API int GetGameSnapshot(Snapshot* output, int bytes);
API int PollGameEvents(GameEvent* output, int capacity);
API void RequestStopGame();
API void ShutdownGame();
API int FindGridPath(const int32_t* grid, int width, int height, int start, int goal, int32_t* output, int capacity);
