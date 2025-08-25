#include "raylib.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

/* ------------------------------ CONFIG ------------------------------ */

#define VIRTUAL_W        1500
#define VIRTUAL_H         800

#define NUM_SEGMENTS      2400
#define SEGMENT_LENGTH     150

#define MAX_PARTICLES       600
#define MAX_COINS           260     // allow enough for queued clusters
#define MAX_FUELCANS         24

#define MAX_CARS            15
#define MAX_MAPS             5

#define SAVE_FILE      "save_iut.dat"

#define DEG_LIMIT_NECK_SNAP  110.0f
#define COLLIDE_BOUNCE_Y       0.18f
#define COIN_VALUE               5

// coin cluster spawning every ~5 seconds
#define CLUSTER_INTERVAL_SEC    5.0f
#define CLUSTER_SIZE            10
#define CLUSTER_SPACING_PX      40     // pixels between coins inside the row
#define COIN_ABOVE_GROUND     120.0f   // vertical offset from ground

// fuel
#define FUEL_ABOVE_GROUND     160.0f   // higher than before so it’s reachable

/* ------------------------------ TYPES ------------------------------ */

typedef enum {
    STATE_MENU = 0,
    STATE_SELECT,
    STATE_SELECT_MAP,
    STATE_GARAGE,
    STATE_SETTINGS,
    STATE_GAMEPLAY,
    STATE_PAUSE,
    STATE_EXIT
} GameState;

typedef struct {
    Vector2 pos;
    Vector2 vel;
    float   radius;
    bool    onGround;
    bool    wasOnGround;
    float   rotation;     // visual spin
} Wheel;

typedef struct {
    // dynamic
    Vector2 pos;
    float   angle;        // body angle (radians)
    float   wobble;       // visual bounce
    Wheel   left, right;

    // immutable geometry (from spec + tire upgrade)
    float   wheelBase;    // distance between wheel centers
    float   wheelRadius;
} Car;

typedef struct {
    // base stats
    const char *name;
    float baseAccel;        // throttle accel
    float baseMaxSpeed;
    float baseFuel;
    float baseSuspAir;      // instability target when airborne (lower => more stable)
    float wheelBase;
    float wheelRadius;
    int   price;

    // media
    const char *bodyPng;    // body texture
    const char *wheelPng;   // wheel texture

    // progress
    bool unlocked;
    int  lvlEngine;
    int  lvlFuel;
    int  lvlSusp;
    int  lvlTire;
} CarSpec;

typedef struct {
    const char *name;
    float gravity;
    float friction;
    float roughness;     // slope chaos (0..1)
    Color sky;
    Color ground;
    const char *thumbPng;
    bool isIutSquare;    // if true, square/step hills
} MapSpec;

typedef struct {
    Vector2 pos;
    Vector2 vel;
    float size;
    float life;
    Color color;
    bool  active;
} Particle;

typedef struct { Vector2 pos; bool active; } Coin;
typedef struct { Vector2 pos; bool active; } FuelCan;

typedef struct {
    int  coins;
    bool unlocked[MAX_CARS];
    int  lvlEngine[MAX_CARS];
    int  lvlFuel[MAX_CARS];
    int  lvlSusp[MAX_CARS];
    int  lvlTire[MAX_CARS];
    int  selectedCar;
    int  selectedMap;

    // achievements
    bool achFirstFlip;
    bool ach5kDistance;
    bool achMaxSpeed;
    bool ach200CoinsRun;
} SaveData;

/* ------------------------------ GLOBALS ------------------------------ */

// world/terrain
static float gHeights[NUM_SEGMENTS];
static bool  gSquareIut = false;

// objects
static Particle gParticles[MAX_PARTICLES];
static Coin     gCoins[MAX_COINS];
static FuelCan  gFuelCans[MAX_FUELCANS];

// selection
static CarSpec  gCars[MAX_CARS];
static int      gCarCount = 0;
static MapSpec  gMaps[MAX_MAPS];
static int      gMapCount = 0;
static int      gSelectedCar = 0;
static int      gSelectedMap = 0;

// runtime
static GameState gState = STATE_MENU;

static Car   gPlayer;
static Camera2D gCam;
static bool  gGameOver = false;

static float gFuel = 100.0f;
static float gFuelUsePerTick = 0.02f;

static int   gScore = 0;
static int   gRunCoins = 0;
static float gRunDistance = 0;
static float gMaxSpeedSeen = 0;

// physics tuning (affected by car & map)
static float P_ACCEL = 0.3f;
static float P_MAXS  = 45.0f;
static float P_AIR_TARGET = 10.0f;
static float P_GRAV  = 0.7f;
static float P_FRIC  = 0.985f;

// springs/air torque (retuned to reduce shake)
static float AXLE_K     = 0.28f;   // spring strength
static float AXLE_DAMP  = 0.45f;   // much higher -> settles faster
static float LAND_TILT  = 0.08f;   // softer landing pop
static float AIR_TILT   = 0.0030f; // slightly calmer in air

// extra damping when both wheels grounded
static float GROUNDED_VEL_DAMP = 0.85f;

// textures / sounds
static Texture2D TEX_CAR[MAX_CARS] = {0};
static Texture2D TEX_WHEEL[MAX_CARS] = {0};

static Texture2D TEX_COIN   = {0};
static Texture2D TEX_FUEL   = {0};
static Texture2D TEX_WARN   = {0};
static Texture2D TEX_BACK   = {0};
static Texture2D TEX_SND_ON = {0};
static Texture2D TEX_SND_OFF= {0};

static Texture2D TEX_MAP_THUMB[MAX_MAPS] = {0};

static Sound S_PICKUP = {0};
static Sound S_ACH    = {0};
static Music M_BGM    = {0};

static bool SND_PICKUP = false;
static bool SND_ACHV   = false;
static bool MUS_BGM    = false;

static bool gSoundOn = true;

// UI helpers
static int toastTimer = 0;
static char toastText[64] = {0};

// screen size cache
static int gScreenW = VIRTUAL_W;
static int gScreenH = VIRTUAL_H;

/* ------------------------------ UTILS ------------------------------ */

static float Clampf(float v, float a, float b) { return (v < a) ? a : (v > b) ? b : v; }

static void Toast(const char* txt)
{
    strncpy(toastText, txt, 60);
    toastText[60] = 0;
    toastTimer = 160;
}

/* ------------------------------ TERRAIN ------------------------------ */

static float Lerp(float a, float b, float t) { return a + (b - a)*t; }

static void GenerateTerrain(bool square, float roughness)
{
    gSquareIut = square;

    // Start mid-height
    float h = 420.0f;
    float slope = 0.0f;

    // Amplify ranges to make much bigger, steeper terrain
    float slopeClamp = Lerp(18.0f, 36.0f, roughness);  // allows steeper slopes on rough maps
    float baseStep   = Lerp(10.0f, 22.0f, roughness);  // per-segment vertical change scale

    for (int i = 0; i < NUM_SEGMENTS; i++)
    {
        // random drift in slope
        float rnd = (float)GetRandomValue(-8, 8) * (0.35f + roughness * 0.85f);
        slope += rnd;

        // occasional big up/down punches (cliffs/valleys)
        if (GetRandomValue(1,100) < (int)(10 + roughness*10)) slope += GetRandomValue(18, 32) * (0.5f + roughness);
        if (GetRandomValue(1,100) < (int)(10 + roughness*10)) slope -= GetRandomValue(18, 32) * (0.5f + roughness);

        slope = Clampf(slope, -slopeClamp, slopeClamp);
        h += square ? roundf(slope) * baseStep : slope * baseStep;
        h = Clampf(h, 40.0f, 760.0f);

        // IUT square hills: quantize more aggressively so it feels step-like
        if (square)
        {
            if (i % 3 == 0) h = roundf(h / 24.0f) * 24.0f;
        }

        gHeights[i] = h;
    }
}

static float GetTerrainY(float x)
{
    if (x <= 0) return gHeights[0];
    int idx = (int)(x / SEGMENT_LENGTH);
    if (idx >= NUM_SEGMENTS - 1) idx = NUM_SEGMENTS - 2;
    float t = (x - idx * SEGMENT_LENGTH) / SEGMENT_LENGTH;

    float y0 = gHeights[idx];
    float y1 = gHeights[idx + 1];

    if (gSquareIut) {
        return y0; // step
    } else {
        // slight tension to emphasize slopes
        return Lerp(y0, y1, t);
    }
}

/* ------------------------------ PARTICLES ------------------------------ */

static Particle gParticlesBuf[MAX_PARTICLES];

static void SpawnParticle(Vector2 pos, Vector2 vel, float size, float life, Color c)
{
    for (int i = 0; i < MAX_PARTICLES; i++)
    {
        if (!gParticles[i].active)
        {
            gParticles[i].pos = pos;
            gParticles[i].vel = vel;
            gParticles[i].size = size;
            gParticles[i].life = life;
            gParticles[i].color= c;
            gParticles[i].active = true;
            return;
        }
    }
}

static void UpdateParticles(void)
{
    for (int i = 0; i < MAX_PARTICLES; i++)
    {
        if (!gParticles[i].active) continue;

        gParticles[i].pos.x += gParticles[i].vel.x;
        gParticles[i].pos.y += gParticles[i].vel.y;
        gParticles[i].vel.y += 0.02f + P_GRAV * 0.02f;

        gParticles[i].life -= 0.04f;
        if (gParticles[i].life <= 0) gParticles[i].active = false;
    }
}

static void DrawParticles(void)
{
    for (int i = 0; i < MAX_PARTICLES; i++)
    {
        if (!gParticles[i].active) continue;
        Color c = gParticles[i].color;
        int a = (int)(gParticles[i].life * 100.0f);
        if (a < 0) a = 0; if (a > 255) a = 255;
        c.a = (unsigned char)a;
        DrawCircleV(gParticles[i].pos, gParticles[i].size, c);
    }
}

/* ------------------------------ WORLD OBJECTS ------------------------------ */

static Coin     gCoinsArr[MAX_COINS];
static FuelCan  gFuelArr[MAX_FUELCANS];

static void ClearCoins(void) { for (int i=0;i<MAX_COINS;i++){ gCoins[i].active=false; } }
static void ClearFuel(void)  { for (int i=0;i<MAX_FUELCANS;i++){ gFuelCans[i].active=false; } }

static void SpawnCoinClusterAt(float startX)
{
    // place a row of 10 coins, slightly arcing up for fun
    int placed = 0;
    for (int i = 0; i < MAX_COINS && placed < CLUSTER_SIZE; i++)
    {
        if (!gCoins[i].active)
        {
            float x = startX + placed * CLUSTER_SPACING_PX;
            float ground = GetTerrainY(x);
            // gentle arc (raise middle coins slightly)
            float arc = 1.0f - fabsf((placed - (CLUSTER_SIZE-1)/2.0f)) / ((CLUSTER_SIZE-1)/2.0f);
            float y = ground - (COIN_ABOVE_GROUND + arc * 24.0f);
            gCoins[i].pos = (Vector2){ x, y };
            gCoins[i].active = true;
            placed++;
        }
    }
}

static void ScatterFuelCansLongRun(void)
{
    ClearFuel();
    // fuel every ~900-1300 px along the run, placed higher than before
    int fi = 0;
    int x2 = 600 * SEGMENT_LENGTH;
    while (x2 < NUM_SEGMENTS * SEGMENT_LENGTH && fi < MAX_FUELCANS)
    {
        int step = GetRandomValue(900, 1300);
        x2 += step;
        float fx = (float)x2;
        float fy = GetTerrainY(fx) - FUEL_ABOVE_GROUND; // higher placement
        gFuelCans[fi].pos = (Vector2){ fx, fy };
        gFuelCans[fi].active = true;
        fi++;
    }
}

/* ------------------------------ CAR & PHYSICS ------------------------------ */

static Car MakeCar(Vector2 start, float wheelBase, float wheelR)
{
    Car c = {0};
    c.pos = start;
    c.wheelBase = wheelBase;
    c.wheelRadius = wheelR;

    c.left.pos  = (Vector2){ start.x - wheelBase*0.5f, start.y };
    c.right.pos = (Vector2){ start.x + wheelBase*0.5f, start.y };
    c.left.radius  = wheelR;
    c.right.radius = wheelR;

    c.left.rotation = 0;
    c.right.rotation = 0;
    return c;
}

static void EmitDust(Vector2 at, float speedScale, Color ground)
{
    Vector2 v = { GetRandomValue(-12, 2)/20.0f - speedScale*0.3f, GetRandomValue(-12, -4)/20.0f };
    SpawnParticle(at, v, 2.0f + speedScale, 1.0f + speedScale*0.3f, ground);
}

static void EmitExhaust(Vector2 at, float thrust)
{
    Color c = (Color){ 40, 40, 40, 255 };
    Vector2 v = { -0.5f - thrust*0.35f + GetRandomValue(-2,2)/20.0f, -0.2f + GetRandomValue(-2,2)/20.0f };
    SpawnParticle(at, v, 2.0f + thrust*1.8f, 0.7f + thrust*0.3f, c);
}

static void UpdateWheel(Wheel *w)
{
    // gravity
    w->vel.y += P_GRAV;

    // integrate
    w->pos.x += w->vel.x;
    w->pos.y += w->vel.y;

    // spin
    float circ = 2.0f * PI * w->radius;
    w->rotation += (w->vel.x / circ) * 360.0f;
    if (w->rotation > 360) w->rotation -= 360;
    if (w->rotation < 0)   w->rotation += 360;

    // ground collide
    float ty = GetTerrainY(w->pos.x);
    w->wasOnGround = w->onGround;

    if (w->pos.y > ty - w->radius)
    {
        float impactY = w->vel.y;
        w->pos.y = ty - w->radius;

        if (w->vel.y > 0)
        {
            w->vel.y = -w->vel.y * COLLIDE_BOUNCE_Y;
            if (impactY > 5.0f)
            {
                for (int i = 0; i < 6; i++)
                {
                    Vector2 spd = { GetRandomValue(-25,25)/10.0f, GetRandomValue(-25,-8)/10.0f };
                    SpawnParticle(w->pos, spd, GetRandomValue(2,4), 1.0f, (Color){60,60,60,255});
                }
            }
        }
        w->onGround = true;
    }
    else
    {
        w->onGround = false;
    }
}

static void UpdateCar(Car *c, bool throttle, bool tiltLeft, bool tiltRight, Color groundColor)
{
    // engine push (arcade)
    if (throttle)
    {
        float push = P_ACCEL;
        // small assist to keep moving forward
        c->left.vel.x  += push * 0.88f;
        c->right.vel.x += push * 0.88f;

        EmitExhaust((Vector2){ c->pos.x - 32.0f*cosf(c->angle), c->pos.y - 10.0f }, push*3.0f);
    }

    // air tilt
    if (!c->left.onGround || !c->right.onGround) {
        if (tiltLeft)  { c->left.vel.y  -= AIR_TILT*80;  c->right.vel.y += AIR_TILT*80; }
        if (tiltRight) { c->left.vel.y  += AIR_TILT*80;  c->right.vel.y -= AIR_TILT*80; }
    }

    // friction & cap
    c->left.vel.x  *= P_FRIC;
    c->right.vel.x *= P_FRIC;
    c->left.vel.x   = Clampf(c->left.vel.x,  -P_MAXS, P_MAXS);
    c->right.vel.x  = Clampf(c->right.vel.x, -P_MAXS, P_MAXS);

    // integrate wheels
    UpdateWheel(&c->left);
    UpdateWheel(&c->right);

    // extra damping if both grounded -> removes rocking after landing
    if (c->left.onGround && c->right.onGround) {
        c->left.vel.y  *= GROUNDED_VEL_DAMP;
        c->right.vel.y *= GROUNDED_VEL_DAMP;
    }

    // landing tilt pop (reduced)
    if (c->left.onGround && !c->left.wasOnGround)  { c->left.vel.y  -= LAND_TILT*20; c->right.vel.y += LAND_TILT*20; }
    if (c->right.onGround && !c->right.wasOnGround){ c->right.vel.y -= LAND_TILT*20; c->left.vel.y  += LAND_TILT*20; }

    // soft axle constraint (spring + damping)
    Vector2 axis = { c->right.pos.x - c->left.pos.x, c->right.pos.y - c->left.pos.y };
    float dist = sqrtf(axis.x*axis.x + axis.y*axis.y);
    if (dist < 1) dist = 1.0f;

    Vector2 n = { axis.x / dist, axis.y / dist };

    float stretch = dist - c->wheelBase;

    float dvx = c->right.vel.x - c->left.vel.x;
    float dvy = c->right.vel.y - c->left.vel.y;
    float rel = dvx*n.x + dvy*n.y;

    float F = -(AXLE_K * stretch + AXLE_DAMP * rel);

    c->left.vel.x  -= n.x * F * 0.5f;
    c->left.vel.y  -= n.y * F * 0.5f;
    c->right.vel.x += n.x * F * 0.5f;
    c->right.vel.y += n.y * F * 0.5f;

    // recompute body
    axis.x = c->right.pos.x - c->left.pos.x;
    axis.y = c->right.pos.y - c->left.pos.y;
    c->angle = atan2f(axis.y, axis.x);

    c->pos.x = (c->left.pos.x + c->right.pos.x) * 0.5f;
    c->pos.y = (c->left.pos.y + c->right.pos.y) * 0.5f - 48.0f;

    // air wobble
    float target = (c->left.onGround && c->right.onGround) ? 0.0f : P_AIR_TARGET;
    c->wobble += (target - c->wobble) * 0.12f;

    // dust
    if (c->left.onGround  && fabsf(c->left.vel.x)  > 0.8f) EmitDust(c->left.pos,  fabsf(c->left.vel.x)*0.05f, groundColor);
    if (c->right.onGround && fabsf(c->right.vel.x) > 0.8f) EmitDust(c->right.pos, fabsf(c->right.vel.x)*0.05f, groundColor);

    // metrics
    float speedAvg = (fabsf(c->left.vel.x) + fabsf(c->right.vel.x)) * 0.5f;
    if (speedAvg > gMaxSpeedSeen) gMaxSpeedSeen = speedAvg;
}

/* ------------------------------ CONTENT ------------------------------ */

static void AddCar(
    const char *name,
    float accel, float maxs, float fuel, float suspAir,
    float wheelBase, float wheelR,
    int price,
    const char *bodyPng, const char *wheelPng,
    bool unlocked)
{
    CarSpec *cs = &gCars[gCarCount++];
    cs->name = name;
    cs->baseAccel = accel;
    cs->baseMaxSpeed = maxs;
    cs->baseFuel = fuel;
    cs->baseSuspAir = suspAir;
    cs->wheelBase = wheelBase;
    cs->wheelRadius = wheelR;
    cs->price = price;
    cs->bodyPng = bodyPng;
    cs->wheelPng = wheelPng;
    cs->unlocked = unlocked;
    cs->lvlEngine = unlocked ? 1 : 0;
    cs->lvlFuel   = unlocked ? 1 : 0;
    cs->lvlSusp   = unlocked ? 1 : 0;
    cs->lvlTire   = unlocked ? 1 : 0;
}

static void InitCars(void)
{
    gCarCount = 0;

    // Use PNG-like names for display, plus special IUT vehicles
    AddCar("jeep.png",        0.30f, 44.0f, 100.0f, 10.0f, 150.0f, 30.0f,   0, "car_jeep.png",     "wheel_jeep.png",     true);
    AddCar("motobike.png",    0.36f, 50.0f,  90.0f, 12.0f, 140.0f, 26.0f, 120, "car_bike.png",     "wheel_bike.png",     false);
    AddCar("monster.png",     0.28f, 55.0f, 120.0f,  8.0f, 170.0f, 34.0f, 300, "car_monster.png",  "wheel_monster.png",  false);
    AddCar("race_car.png",    0.40f, 62.0f,  95.0f,  9.0f, 160.0f, 28.0f, 500, "car_race.png",     "wheel_race.png",     false);
    AddCar("buggy.png",       0.34f, 48.0f, 100.0f, 10.5f,155.0f, 28.0f, 180, "car_buggy.png",     "wheel_buggy.png",    false);
    AddCar("tractor.png",     0.26f, 42.0f, 130.0f,  8.5f,180.0f, 36.0f, 350, "car_tractor.png",   "wheel_tractor.png",  false);
    AddCar("bus.png",         0.24f, 50.0f, 140.0f,  9.5f,210.0f, 32.0f, 420, "car_bus.png",       "wheel_bus.png",      false);
    AddCar("suv.png",         0.33f, 52.0f, 110.0f,  9.0f,165.0f, 30.0f, 260, "car_suv.png",       "wheel_jeep.png",     false);
    AddCar("sports.png",      0.42f, 64.0f,  95.0f,  9.0f,160.0f, 28.0f, 520, "car_sport.png",     "wheel_race.png",     false);
    AddCar("truck.png",       0.28f, 46.0f, 135.0f,  8.5f,190.0f, 34.0f, 340, "car_truck.png",     "wheel_truck.png",    false);
    AddCar("dune.png",        0.36f, 54.0f, 105.0f, 10.0f,165.0f, 30.0f, 280, "car_dune.png",      "wheel_buggy.png",    false);
    AddCar("tank.png",        0.22f, 40.0f, 160.0f,  7.0f,200.0f, 38.0f, 600, "car_tank.png",      "wheel_tank.png",     false);
    AddCar("police.png",      0.38f, 58.0f,  98.0f,  9.0f,160.0f, 28.0f, 300, "car_police.png",    "wheel_race.png",     false);
    AddCar("iut_bus.png",     0.25f, 50.0f, 140.0f,  9.0f,215.0f, 32.0f, 420, "car_iut_bus.png",   "wheel_bus.png",      false);
    AddCar("iut_formula.png", 0.48f, 70.0f,  90.0f,  8.5f,165.0f, 26.0f, 700, "car_iut_f1.png",    "wheel_formula.png",  false);
    // We already have 15 here; replace any you don't have art for.
}

static void InitMaps(void)
{
    gMapCount = 0;

    // Roughness increased a bit to make maps tougher; last one is IUT with square hills
    gMaps[gMapCount++] = (MapSpec){ "Countryside", 0.74f, 0.984f, 0.55f, (Color){135,206,235,255}, DARKGREEN,  "map_hills.png", false };
    gMaps[gMapCount++] = (MapSpec){ "Desert",      0.82f, 0.980f, 0.70f, (Color){250,214,165,255}, (Color){194,178,128,255}, "map_desert.png", false };
    gMaps[gMapCount++] = (MapSpec){ "Moon",        0.20f, 0.995f, 0.50f, (Color){30,30,40,255},    LIGHTGRAY,  "map_moon.png",  false };
    gMaps[gMapCount++] = (MapSpec){ "Mars",        1.05f, 0.972f, 0.78f, (Color){255,180,140,255}, (Color){220,100,70,255}, "map_mars.png",  false };
    gMaps[gMapCount++] = (MapSpec){ "IUT",         0.78f, 0.982f, 0.75f, (Color){150,210,255,255}, (Color){120,160,200,255}, "map_iut.png",   true  };
}

/* ------------------------------ SAVE/LOAD ------------------------------ */

static int gCoinsBank = 0;

static void SaveProgress(void)
{
    SaveData s = {0};
    s.coins = gCoinsBank;
    s.selectedCar = gSelectedCar;
    s.selectedMap = gSelectedMap;

    for (int i = 0; i < gCarCount; i++) {
        s.unlocked[i]  = gCars[i].unlocked;
        s.lvlEngine[i] = gCars[i].lvlEngine;
        s.lvlFuel[i]   = gCars[i].lvlFuel;
        s.lvlSusp[i]   = gCars[i].lvlSusp;
        s.lvlTire[i]   = gCars[i].lvlTire;
    }

    FILE *f = fopen(SAVE_FILE, "wb");
    if (f) {
        fwrite(&s, sizeof(SaveData), 1, f);
        fclose(f);
    }
}

static void LoadProgress(void)
{
    FILE *f = fopen(SAVE_FILE, "rb");
    if (!f) return;

    SaveData s;
    if (fread(&s, sizeof(SaveData), 1, f) == 1) {
        gCoinsBank = s.coins;
        gSelectedCar = (s.selectedCar >= 0 && s.selectedCar < gCarCount) ? s.selectedCar : 0;
        gSelectedMap = (s.selectedMap >= 0 && s.selectedMap < gMapCount) ? s.selectedMap : 0;
        for (int i = 0; i < gCarCount; i++) {
            gCars[i].unlocked = s.unlocked[i];
            gCars[i].lvlEngine = s.lvlEngine[i];
            gCars[i].lvlFuel   = s.lvlFuel[i];
            gCars[i].lvlSusp   = s.lvlSusp[i];
            gCars[i].lvlTire   = s.lvlTire[i];
        }
    }
    fclose(f);
}

/* ------------------------------ ASSETS ------------------------------ */

static Texture2D TryLoadTex(const char *file)
{
    Texture2D t = {0};
    if (file && FileExists(file)) t = LoadTexture(file);
    return t;
}

static void LoadAssets(void)
{
    // cars
    for (int i = 0; i < gCarCount; i++) {
        TEX_CAR[i]   = TryLoadTex(gCars[i].bodyPng);
        TEX_WHEEL[i] = TryLoadTex(gCars[i].wheelPng);
    }

    // objects/ui
    TEX_COIN   = TryLoadTex("coin.png");
    TEX_FUEL   = TryLoadTex("fuel.png");
    TEX_WARN   = TryLoadTex("warning.png");
    TEX_BACK   = TryLoadTex("back.png");
    TEX_SND_ON = TryLoadTex("sound_on.png");
    TEX_SND_OFF= TryLoadTex("sound_off.png");

    for (int m = 0; m < gMapCount; m++) TEX_MAP_THUMB[m] = TryLoadTex(gMaps[m].thumbPng);

    // sounds
    if (FileExists("pickup.wav"))  { S_PICKUP = LoadSound("pickup.wav");  SND_PICKUP = true; }
    if (FileExists("achievement.wav")) { S_ACH = LoadSound("achievement.wav"); SND_ACHV = true; }
    if (FileExists("bgm.ogg"))     { M_BGM = LoadMusicStream("bgm.ogg"); MUS_BGM = true; }
}

static void UnloadAssets(void)
{
    for (int i = 0; i < gCarCount; i++) {
        if (TEX_CAR[i].id)   UnloadTexture(TEX_CAR[i]);
        if (TEX_WHEEL[i].id) UnloadTexture(TEX_WHEEL[i]);
    }
    if (TEX_COIN.id)   UnloadTexture(TEX_COIN);
    if (TEX_FUEL.id)   UnloadTexture(TEX_FUEL);
    if (TEX_WARN.id)   UnloadTexture(TEX_WARN);
    if (TEX_BACK.id)   UnloadTexture(TEX_BACK);
    if (TEX_SND_ON.id) UnloadTexture(TEX_SND_ON);
    if (TEX_SND_OFF.id)UnloadTexture(TEX_SND_OFF);
    for (int m = 0; m < gMapCount; m++) if (TEX_MAP_THUMB[m].id) UnloadTexture(TEX_MAP_THUMB[m]);

    if (SND_PICKUP) UnloadSound(S_PICKUP);
    if (SND_ACHV)   UnloadSound(S_ACH);
    if (MUS_BGM)    UnloadMusicStream(M_BGM);
}

/* ------------------------------ TUNING APPLY ------------------------------ */

static void ApplySelectedTuning(void)
{
    CarSpec *cs = &gCars[gSelectedCar];
    MapSpec *ms = &gMaps[gSelectedMap];

    // engine levels buff
    P_ACCEL = cs->baseAccel * (1.0f + 0.10f * cs->lvlEngine);
    P_MAXS  = cs->baseMaxSpeed + 7.0f * (float)cs->lvlEngine;

    gFuel   = cs->baseFuel + 18.0f * (float)cs->lvlFuel;
    gFuelUsePerTick = 0.021f * (1.0f + 0.02f * (float)cs->lvlEngine);

    // suspension (air wobble lower = more stable; upgrade decreases it)
    P_AIR_TARGET = cs->baseSuspAir * (1.0f - 0.07f * (float)cs->lvlSusp);
    if (P_AIR_TARGET < 3.0f) P_AIR_TARGET = 3.0f;

    // tires (grow radius)
    float tireScale = 1.0f + 0.06f * (float)(cs->lvlTire - 1);
    float wr = cs->wheelRadius * tireScale;

    // map physics
    P_GRAV = ms->gravity;
    P_FRIC = ms->friction;

    // init player
    gPlayer = MakeCar((Vector2){ 200, 200 }, cs->wheelBase, wr);
}

/* ------------------------------ GAME SETUP / START RUN ------------------------------ */

// coin cluster timer
static float gClusterTimer = 0.0f;

static void StartRun(void)
{
    MapSpec *ms = &gMaps[gSelectedMap];

    ApplySelectedTuning();
    GenerateTerrain(ms->isIutSquare, ms->roughness);

    // we now spawn coin clusters over time during gameplay; just clear any leftovers
    ClearCoins();
    ScatterFuelCansLongRun();

    gRunCoins = 0;
    gRunDistance = 0;
    gMaxSpeedSeen = 0;
    gScore = 0;
    gGameOver = false;

    // camera
    gCam.target = gPlayer.pos;
    gCam.offset = (Vector2){ gScreenW*0.5f, gScreenH*0.5f };
    gCam.rotation = 0;
    gCam.zoom = 1.0f;

    // reset cluster timer
    gClusterTimer = 0.0f;
}

/* ------------------------------ LOGIC: PICKUPS / HUD / FAIL ------------------------------ */

static void UpdatePickups(bool accelerating)
{
    if (accelerating) gFuel -= gFuelUsePerTick;
    if (gFuel < 0) { gFuel = 0; gGameOver = true; }

    // coins (2x bigger -> enlarge collision)
    Rectangle carBox = (Rectangle){ gPlayer.pos.x-20, gPlayer.pos.y-20, 40, 40 };

    for (int i = 0; i < MAX_COINS; i++)
    {
        if (!gCoins[i].active) continue;
        Rectangle coinRect = { gCoins[i].pos.x-28, gCoins[i].pos.y-28, 56, 56 }; // 2x hitbox
        if (CheckCollisionRecs(coinRect, carBox))
        {
            gCoins[i].active = false;
            gRunCoins++;
            if (SND_PICKUP && gSoundOn) PlaySound(S_PICKUP);

            for (int p = 0; p < 10; p++)
            {
                Vector2 v = { GetRandomValue(-20,20)/15.0f, GetRandomValue(-30,-10)/15.0f };
                SpawnParticle(gCoins[i].pos, v, 3.0f, 1.2f, GOLD);
            }
        }
    }

    // fuel cans (placed higher)
    for (int f = 0; f < MAX_FUELCANS; f++)
    {
        if (!gFuelCans[f].active) continue;
        Rectangle fuelRect = { gFuelCans[f].pos.x, gFuelCans[f].pos.y, 36, 36 };
        if (CheckCollisionRecs(fuelRect, carBox))
        {
            gFuel += 60.0f;
            if (gFuel > 160.0f) gFuel = 160.0f;
            gFuelCans[f].active = false;

            if (SND_PICKUP && gSoundOn) PlaySound(S_PICKUP);
            for (int p = 0; p < 12; p++) {
                Vector2 v = { GetRandomValue(-20,20)/16.0f, GetRandomValue(-30,-10)/16.0f };
                SpawnParticle(gFuelCans[f].pos, v, 3.0f, 1.0f, (Color){50,200,50,255});
            }
        }
    }
}

static bool CheckNeckSnap(void)
{
    float deg = fabsf(gPlayer.angle * RAD2DEG);
    if (deg > DEG_LIMIT_NECK_SNAP && (gPlayer.left.onGround || gPlayer.right.onGround)) return true;
    return false;
}

static void UpdateScore(void)
{
    static float lastX = 200.0f;
    float dx = gPlayer.pos.x - lastX;
    if (dx > 0) {
        gRunDistance += dx * 0.02f; // scale to "meters"
        lastX = gPlayer.pos.x;
    }

    gScore = (int)(gRunDistance) + gRunCoins * COIN_VALUE;
}

/* ------------------------------ COIN CLUSTER SCHEDULER ------------------------------ */

static void UpdateCoinClusters(void)
{
    // spawn a coin row every CLUSTER_INTERVAL_SEC seconds of gameplay
    gClusterTimer += GetFrameTime();
    if (gClusterTimer >= CLUSTER_INTERVAL_SEC)
    {
        gClusterTimer = 0.0f;

        float ahead = 320.0f; // spawn in front of the player
        float startX = gPlayer.pos.x + ahead;

        // clamp inside world
        if (startX < SEGMENT_LENGTH) startX = SEGMENT_LENGTH;
        if (startX > NUM_SEGMENTS * SEGMENT_LENGTH - CLUSTER_SIZE * CLUSTER_SPACING_PX)
            startX = NUM_SEGMENTS * SEGMENT_LENGTH - CLUSTER_SIZE * CLUSTER_SPACING_PX - 10;

        SpawnCoinClusterAt(startX);
    }
}

/* ------------------------------ UI PRIMS ------------------------------ */

static bool Button(Rectangle r, const char* label, int fontSize)
{
    Vector2 m = GetMousePosition();
    bool hover = CheckCollisionPointRec(m, r);

    DrawRectangleRounded(r, 0.2f, 6, hover ? (Color){235,238,245,255} : (Color){220,224,236,255});
    DrawRectangleRoundedLines(r, 0.2f, 6, (Color){40,40,60,255});

    int tw = MeasureText(label, fontSize);
    DrawText(label, (int)(r.x + r.width/2 - tw/2), (int)(r.y + r.height/2 - fontSize/2), fontSize, (Color){40,40,60,255});

    return hover && IsMouseButtonPressed(MOUSE_LEFT_BUTTON);
}

static bool ImageButton(Texture2D tex, Rectangle dest, const char* fallbackText)
{
    Vector2 m = GetMousePosition();
    bool hover = CheckCollisionPointRec(m, dest);

    if (tex.id != 0)
    {
        DrawTexturePro(tex, (Rectangle){0,0,(float)tex.width,(float)tex.height}, dest, (Vector2){0,0}, 0, WHITE);
    }
    else
    {
        DrawRectangleRounded(dest, 0.2f, 6, hover ? (Color){235,238,245,255} : (Color){220,224,236,255});
        if (fallbackText) {
            int fs = 22;
            int tw = MeasureText(fallbackText, fs);
            DrawText(fallbackText, (int)(dest.x + dest.width/2 - tw/2), (int)(dest.y + dest.height/2 - fs/2), fs, (Color){40,40,60,255});
        }
    }
    DrawRectangleLinesEx(dest, 1.0f, (Color){40,40,60,255});

    return hover && IsMouseButtonPressed(MOUSE_LEFT_BUTTON);
}

/* ------------------------------ DRAW HELPERS ------------------------------ */

static void DrawTerrain(Color ground, Color sky)
{
    ClearBackground(sky);

    // simple polyline
    int sx = (int)(gCam.target.x - gScreenW);
    int ex = (int)(gCam.target.x + gScreenW);

    for (int x = sx; x < ex; x += 8) {
        float y1 = GetTerrainY((float)x);
        float y2 = GetTerrainY((float)(x + 8));
        DrawLine(x, (int)y1, x+8, (int)y2, ground);
    }
}

static void DrawCarEntity(const Car *car, int carIndex)
{
    const Texture2D body = TEX_CAR[carIndex];
    const Texture2D wheel= TEX_WHEEL[carIndex];

    // wheels first
    if (wheel.id != 0)
    {
        DrawTexturePro(
            wheel,
            (Rectangle){0,0,(float)wheel.width,(float)wheel.height},
            (Rectangle){ car->left.pos.x, car->left.pos.y, car->left.radius*2, car->left.radius*2 },
            (Vector2){ car->left.radius, car->left.radius },
            car->left.rotation,
            WHITE
        );

        DrawTexturePro(
            wheel,
            (Rectangle){0,0,(float)wheel.width,(float)wheel.height},
            (Rectangle){ car->right.pos.x, car->right.pos.y, car->right.radius*2, car->right.radius*2 },
            (Vector2){ car->right.radius, car->right.radius },
            car->right.rotation,
            WHITE
        );
    }
    else
    {
        DrawCircleV(car->left.pos, car->left.radius, DARKGRAY);
        DrawCircleV(car->right.pos,car->right.radius, DARKGRAY);
    }

    // body
    if (body.id != 0)
    {
        DrawTexturePro(
            body,
            (Rectangle){0,0,(float)body.width,(float)body.height},
            (Rectangle){ car->pos.x, car->pos.y - car->wobble, body.width*0.5f, body.height*0.5f },
            (Vector2){ body.width*0.25f, body.height*0.25f },
            car->angle * RAD2DEG,
            WHITE
        );
    }
    else
    {
        Rectangle b = { car->pos.x - 60, car->pos.y - 20 - car->wobble, 120, 40 };
        DrawRectanglePro(b, (Vector2){60,20}, car->angle * RAD2DEG, RED);
        DrawRectangleLinesEx(b, 2, BLACK);
    }
}

static void DrawHUD(void)
{
    // place on screen edges (adaptive to resize)
    int margin = 20;
    int barW = 260;
    int barH = 24;

    DrawRectangle(margin, margin, barW, barH, (Color){220,220,230,255});
    int fw = (int)Clampf(gFuel * 2.0f, 0, barW);
    Color fc = (gFuel <= 20) ? RED : (gFuel <= 40) ? ORANGE : GREEN;
    DrawRectangle(margin, margin, fw, barH, fc);
    DrawRectangleLines(margin, margin, barW, barH, BLACK);

    DrawText(TextFormat("Fuel: %.0f%%", gFuel), margin, margin + 30, 18, (Color){40,40,60,255});
    DrawText(TextFormat("Bank Coins: %d", gCoinsBank), margin, margin + 54, 20, GOLD);
    DrawText(TextFormat("Run Coins: %d", gRunCoins), margin, margin + 80, 20, GOLD);
    DrawText(TextFormat("Distance: %.0fm", gRunDistance), margin, margin + 106, 20, (Color){50,50,70,255});
    DrawText(TextFormat("Points: %d", gScore), margin, margin + 132, 22, (Color){30,30,50,255});

    if (gFuel <= 20) {
        if (TEX_WARN.id) DrawTexture(TEX_WARN, gScreenW/2 - TEX_WARN.width/2, 20, WHITE);
        DrawText("FUEL LOW!", gScreenW/2 - 100, 28, 36, RED);
    }

    if (toastTimer > 0) {
        int w = MeasureText(toastText, 26) + 20;
        DrawRectangle(gScreenW/2 - w/2, 90, w, 36, (Color){0,0,0,120});
        DrawText(toastText, gScreenW/2 - w/2 + 10, 98, 26, RAYWHITE);
    }
}

/* ------------------------------ SCREENS ------------------------------ */

static void DrawMainMenu(void)
{
    ClearBackground((Color){20,24,36,255});

    int titleSize = 48;
    const char *title = "HILL CLIMB (IUT Extended)";
    int tw = MeasureText(title, titleSize);
    DrawText(title, gScreenW/2 - tw/2, 120, titleSize, RAYWHITE);

    if (Button((Rectangle){ gScreenW/2 - 220, 240, 440, 60 }, "Start", 28)) gState = STATE_SELECT;
    if (Button((Rectangle){ gScreenW/2 - 220, 320, 440, 60 }, "Garage", 28)) gState = STATE_GARAGE;
    if (Button((Rectangle){ gScreenW/2 - 220, 400, 440, 60 }, "Settings", 28)) gState = STATE_SETTINGS;
    if (Button((Rectangle){ gScreenW/2 - 220, 480, 440, 60 }, "Exit", 28)) gState = STATE_EXIT;

    DrawText("Controls: Right=Throttle, Left/Right (air)=Tilt, P=Pause, Enter=Retry, F11=Fullscreen",
             gScreenW/2 - 520, gScreenH - 56, 18, LIGHTGRAY);

    // debug coins
    if (IsKeyPressed(KEY_F1)) { gCoinsBank += 100; Toast("+100 coins (debug)"); }
}

static void DrawSelectScreen(void)
{
    ClearBackground((Color){24,26,36,255});

    DrawText("Select Car", 60, 40, 36, RAYWHITE);

    // car grid
    int cols = 5;
    int cardW = 260, cardH = 200;
    int startX = 60, startY = 100, padX = 20, padY = 20;

    for (int i = 0; i < gCarCount; i++)
    {
        int col = i % cols;
        int row = i / cols;

        Rectangle card = { startX + col*(cardW + padX), startY + row*(cardH + padY), (float)cardW, (float)cardH };

        DrawRectangleRounded(card, 0.06f, 6, (Color){235,238,245,255});
        DrawRectangleRoundedLines(card, 0.06f, 6, (Color){40,40,60,255});

        // name (PNG-like)
        DrawText(gCars[i].name, (int)card.x + 12, (int)card.y + 10, 20, (Color){30,30,50,255});

        // thumbnail
        if (TEX_CAR[i].id != 0)
        {
            float scale = 0.4f;
            DrawTexturePro(
                TEX_CAR[i],
                (Rectangle){0,0,(float)TEX_CAR[i].width,(float)TEX_CAR[i].height},
                (Rectangle){ card.x + card.width/2, card.y + 106, TEX_CAR[i].width*scale, TEX_CAR[i].height*scale },
                (Vector2){ TEX_CAR[i].width*scale/2, TEX_CAR[i].height*scale/2 },
                0.0f,
                WHITE
            );
        }

        // lock / select
        if (!gCars[i].unlocked)
        {
            DrawRectangle((int)card.x, (int)card.y, (int)card.width, (int)card.height, (Color){0,0,0,80});
            DrawText(TextFormat("LOCKED (%d)", gCars[i].price), (int)card.x + 12, (int)card.y + card.height - 30, 20, RED);

            if (Button((Rectangle){ card.x + card.width - 140, card.y + card.height - 44, 120, 34 }, "Unlock", 20))
            {
                if (gCoinsBank >= gCars[i].price) {
                    gCoinsBank -= gCars[i].price;
                    gCars[i].unlocked = true;
                    Toast("Car unlocked!");
                    SaveProgress();
                } else {
                    Toast("Not enough coins");
                }
            }
        }
        else
        {
            if (Button((Rectangle){ card.x + card.width - 140, card.y + card.height - 44, 120, 34 }, "Select", 20))
            {
                gSelectedCar = i;
            }
        }
    }

    // start -> next screen (map)
    if (Button((Rectangle){ gScreenW - 220, 28, 180, 42 }, "Next: Map", 22)) {
        gState = STATE_SELECT_MAP;
    }

    if (ImageButton(TEX_BACK, (Rectangle){ 20, 20, 56, 56 }, "Back")) {
        gState = STATE_MENU;
    }
}

static void DrawSelectMap(void)
{
    ClearBackground((Color){18,20,28,255});

    DrawText("Select Map", 60, 40, 36, RAYWHITE);

    for (int m = 0; m < gMapCount; m++)
    {
        Rectangle card = { 60 + m*(220), 120, 200, 140 };
        DrawRectangleRounded(card, 0.06f, 6, (Color){235,238,245,255});
        DrawRectangleRoundedLines(card, 0.06f, 6, (Color){40,40,60,255});
        DrawText(gMaps[m].name, (int)card.x + 10, (int)card.y + 8, 20, (Color){30,30,50,255});

        if (TEX_MAP_THUMB[m].id != 0) {
            float scale = 0.32f;
            DrawTexturePro(
                TEX_MAP_THUMB[m],
                (Rectangle){0,0,(float)TEX_MAP_THUMB[m].width,(float)TEX_MAP_THUMB[m].height},
                (Rectangle){ card.x + card.width/2, card.y + 78, TEX_MAP_THUMB[m].width*scale, TEX_MAP_THUMB[m].height*scale },
                (Vector2){ TEX_MAP_THUMB[m].width*scale/2, TEX_MAP_THUMB[m].height*scale/2 },
                0, WHITE
            );
        }

        if (Button((Rectangle){ card.x + card.width - 120, card.y + card.height - 38, 100, 28 }, "Use", 20)) {
            gSelectedMap = m;
        }
    }

    // start & back
    if (Button((Rectangle){ gScreenW - 220, 28, 180, 42 }, "Start Run", 22)) {
        StartRun();
        gState = STATE_GAMEPLAY;
    }

    if (ImageButton(TEX_BACK, (Rectangle){ 20, 20, 56, 56 }, "Back")) {
        gState = STATE_SELECT; // back to car selection
    }
}

static void DrawGarage(void)
{
    ClearBackground((Color){12,16,24,255});

    CarSpec *cs = &gCars[gSelectedCar];

    DrawText("Garage", 60, 36, 36, RAYWHITE);
    DrawText(TextFormat("Coins: %d", gCoinsBank), 60, 74, 24, GOLD);

    // preview area
    Rectangle panel = (Rectangle){ 60, 110, gScreenW - 120, 500 };
    DrawRectangleRounded(panel, 0.04f, 6, (Color){235,238,245,255});
    DrawRectangleRoundedLines(panel, 0.04f, 6, (Color){40,40,60,255});

    DrawText(TextFormat("Car: %s %s", cs->name, cs->unlocked ? "" : "(LOCKED)"), 80, 126, 28, (Color){40,40,60,255});

    // nav current car
    if (Button((Rectangle){ panel.x + panel.width - 320, panel.y + 14, 120, 36 }, "Prev", 20)) {
        gSelectedCar = (gSelectedCar - 1 + gCarCount) % gCarCount;
        cs = &gCars[gSelectedCar];
    }
    if (Button((Rectangle){ panel.x + panel.width - 180, panel.y + 14, 120, 36 }, "Next", 20)) {
        gSelectedCar = (gSelectedCar + 1) % gCarCount;
        cs = &gCars[gSelectedCar];
    }

    // draw car preview with proper wheels
    {
        float tireScale = 1.0f + 0.06f * (float)(cs->lvlTire - 1);
        float wr = cs->wheelRadius * tireScale;
        float wb = cs->wheelBase;

        Vector2 base = { panel.x + panel.width*0.25f, panel.y + 360 };

        Vector2 L = { base.x - wb*0.5f, base.y };
        Vector2 R = { base.x + wb*0.5f, base.y };

        if (TEX_WHEEL[gSelectedCar].id) {
            DrawTexturePro(TEX_WHEEL[gSelectedCar], (Rectangle){0,0,(float)TEX_WHEEL[gSelectedCar].width,(float)TEX_WHEEL[gSelectedCar].height},
                           (Rectangle){ L.x, L.y, wr*2, wr*2 }, (Vector2){ wr, wr }, 0, WHITE);
            DrawTexturePro(TEX_WHEEL[gSelectedCar], (Rectangle){0,0,(float)TEX_WHEEL[gSelectedCar].width,(float)TEX_WHEEL[gSelectedCar].height},
                           (Rectangle){ R.x, R.y, wr*2, wr*2 }, (Vector2){ wr, wr }, 0, WHITE);
        } else {
            DrawCircleV(L, wr, DARKGRAY);
            DrawCircleV(R, wr, DARKGRAY);
        }

        if (TEX_CAR[gSelectedCar].id) {
            DrawTexturePro(TEX_CAR[gSelectedCar],
                (Rectangle){0,0,(float)TEX_CAR[gSelectedCar].width,(float)TEX_CAR[gSelectedCar].height},
                (Rectangle){ base.x, base.y - 48, TEX_CAR[gSelectedCar].width*0.7f, TEX_CAR[gSelectedCar].height*0.7f },
                (Vector2){ TEX_CAR[gSelectedCar].width*0.35f, TEX_CAR[gSelectedCar].height*0.35f },
                0, WHITE);
        } else {
            Rectangle b = { base.x - 80, base.y - 70, 160, 50 };
            DrawRectangleRec(b, RED);
            DrawRectangleLinesEx(b, 2, BLACK);
        }
    }

    // upgrades UI
    int y = 200;
    Color lab = (Color){40,40,60,255};
    int xL = (int)(panel.x + panel.width*0.48f);

    DrawText(TextFormat("Engine Lv.%d", cs->lvlEngine), xL, y, 24, lab);
    if (Button((Rectangle){ xL + 220, y - 6, 120, 34 }, "Upgrade", 20))
    {
        int cost = 50 + cs->lvlEngine*50;
        if (cs->unlocked && gCoinsBank >= cost && cs->lvlEngine < 10) { gCoinsBank -= cost; cs->lvlEngine++; SaveProgress(); }
        else Toast("Cannot upgrade");
    }

    y += 60;
    DrawText(TextFormat("Fuel Lv.%d", cs->lvlFuel), xL, y, 24, lab);
    if (Button((Rectangle){ xL + 220, y - 6, 120, 34 }, "Upgrade", 20))
    {
        int cost = 40 + cs->lvlFuel*40;
        if (cs->unlocked && gCoinsBank >= cost && cs->lvlFuel < 10) { gCoinsBank -= cost; cs->lvlFuel++; SaveProgress(); }
        else Toast("Cannot upgrade");
    }

    y += 60;
    DrawText(TextFormat("Suspension Lv.%d", cs->lvlSusp), xL, y, 24, lab);
    if (Button((Rectangle){ xL + 220, y - 6, 120, 34 }, "Upgrade", 20))
    {
        int cost = 45 + cs->lvlSusp*45;
        if (cs->unlocked && gCoinsBank >= cost && cs->lvlSusp < 10) { gCoinsBank -= cost; cs->lvlSusp++; SaveProgress(); }
        else Toast("Cannot upgrade");
    }

    y += 60;
    DrawText(TextFormat("Tire Lv.%d", cs->lvlTire), xL, y, 24, lab);
    if (Button((Rectangle){ xL + 220, y - 6, 120, 34 }, "Upgrade", 20))
    {
        int cost = 35 + cs->lvlTire*35;
        if (cs->unlocked && gCoinsBank >= cost && cs->lvlTire < 10) { gCoinsBank -= cost; cs->lvlTire++; SaveProgress(); }
        else Toast("Cannot upgrade");
    }
    if (Button((Rectangle){ xL + 350, y - 6, 120, 34 }, "Downgrade", 20))
    {
        if (cs->unlocked && cs->lvlTire > 1) { cs->lvlTire--; SaveProgress(); }
        else Toast("Cannot downgrade");
    }

    if (!cs->unlocked)
    {
        if (Button((Rectangle){ 80, panel.y + panel.height - 60, 200, 44 }, TextFormat("Unlock (%d)", cs->price), 22))
        {
            if (gCoinsBank >= cs->price) { gCoinsBank -= cs->price; cs->unlocked = true; SaveProgress(); Toast("Unlocked!"); }
            else Toast("Not enough coins");
        }
    }

    // back
    if (ImageButton(TEX_BACK, (Rectangle){ 20, 20, 56, 56 }, "Back")) gState = STATE_MENU;
}

static void DrawSettings(void)
{
    ClearBackground((Color){18,18,24,255});
    DrawText("Settings", 60, 40, 36, RAYWHITE);

    Texture2D snd = gSoundOn ? TEX_SND_ON : TEX_SND_OFF;

    if (ImageButton(snd, (Rectangle){ gScreenW/2 - 40, 160, 80, 80 }, gSoundOn ? "Sound ON" : "Sound OFF"))
    {
        gSoundOn = !gSoundOn;
        SetMasterVolume(gSoundOn ? 1.0f : 0.0f);
        Toast(gSoundOn ? "Sound ON" : "Sound OFF");
    }

    if (ImageButton(TEX_BACK, (Rectangle){ 20, 20, 56, 56 }, "Back")) gState = STATE_MENU;
}

static void DrawGameplay(void)
{
    if (IsKeyPressed(KEY_P)) gState = STATE_PAUSE;

    bool accelerating = IsKeyDown(KEY_RIGHT);
    bool tiltLeft  = IsKeyDown(KEY_LEFT);
    bool tiltRight = IsKeyDown(KEY_RIGHT); // same as throttle for classic feel

    MapSpec *ms = &gMaps[gSelectedMap];

    if (!gGameOver)
    {
        UpdateCar(&gPlayer, accelerating, tiltLeft, tiltRight, ms->ground);
        UpdateParticles();
        UpdateCoinClusters();
        UpdatePickups(accelerating);
        UpdateScore();

        if (CheckNeckSnap()) gGameOver = true;

        // achievements (simple)
        if (gRunDistance >= 5000 && SND_ACHV) { PlaySound(S_ACH); Toast("Achievement: 5km!"); }
        if (gMaxSpeedSeen >= 70.0f && SND_ACHV) { PlaySound(S_ACH); Toast("Achievement: Speed Demon!"); }
        if (gRunCoins >= 200 && SND_ACHV) { PlaySound(S_ACH); Toast("Achievement: Coin Hoarder!"); }
    }
    else
    {
        if (IsKeyPressed(KEY_ENTER)) StartRun();
    }

    // camera follow (update offset in case of resize)
    gCam.target = gPlayer.pos;
    gCam.offset = (Vector2){ gScreenW*0.5f, gScreenH*0.5f };

    BeginMode2D(gCam);
        DrawTerrain(ms->ground, ms->sky);

        // coins (2x size drawing)
        for (int i = 0; i < MAX_COINS; i++)
        {
            if (!gCoins[i].active) continue;
            if (TEX_COIN.id) {
                // scale doubled from 0.08 -> 0.16
                float s = 0.16f;
                DrawTextureEx(TEX_COIN, (Vector2){ gCoins[i].pos.x - TEX_COIN.width*s*0.5f, gCoins[i].pos.y - TEX_COIN.height*s*0.5f }, 0, s, WHITE);
            } else {
                DrawCircleV(gCoins[i].pos, 24, GOLD);
                DrawCircleLines((int)gCoins[i].pos.x, (int)gCoins[i].pos.y, 24, ORANGE);
            }
        }

        // fuel
        for (int f = 0; f < MAX_FUELCANS; f++)
        {
            if (!gFuelCans[f].active) continue;
            if (TEX_FUEL.id) {
                DrawTextureEx(TEX_FUEL, (Vector2){ gFuelCans[f].pos.x, gFuelCans[f].pos.y }, 0, 0.1f, WHITE);
            } else {
                DrawRectangle((int)gFuelCans[f].pos.x, (int)gFuelCans[f].pos.y, 36, 36, GREEN);
            }
        }

        DrawCarEntity(&gPlayer, gSelectedCar);
        DrawParticles();
    EndMode2D();

    DrawHUD();

    if (gGameOver)
    {
        const char *msg = "GAME OVER - Press ENTER to Retry";
        int tw = MeasureText(msg, 36);
        DrawText(msg, gScreenW/2 - tw/2, 220, 36, RED);
    }

    if (ImageButton(TEX_BACK, (Rectangle){ gScreenW - 76, 20, 56, 56 }, "Menu"))
    {
        gState = STATE_MENU;
        gCoinsBank += gRunCoins * COIN_VALUE; // bank run coins at quit
        SaveProgress();
    }
}

static void DrawPause(void)
{
    DrawGameplay(); // draw gameplay underneath
    DrawRectangle(0,0,gScreenW,gScreenH,(Color){0,0,0,140});
    int tw = MeasureText("Paused", 48);
    DrawText("Paused", gScreenW/2 - tw/2, 220, 48, RAYWHITE);

    if (Button((Rectangle){ gScreenW/2 - 140, 300, 280, 52 }, "Resume", 26)) gState = STATE_GAMEPLAY;
    if (Button((Rectangle){ gScreenW/2 - 140, 362, 280, 52 }, "Restart", 26)) { StartRun(); gState = STATE_GAMEPLAY; }
    if (Button((Rectangle){ gScreenW/2 - 140, 424, 280, 52 }, "Quit to Menu", 26)) {
        gState = STATE_MENU;
        gCoinsBank += gRunCoins * COIN_VALUE;
        SaveProgress();
    }
}

/* ------------------------------ MAIN ------------------------------ */

int main(void)
{
    // resizable + vsync; allow hi-DPI users to stretch freely
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_VSYNC_HINT);
    InitWindow(VIRTUAL_W, VIRTUAL_H, "Hill Climb (IUT Extended) - Raylib");
    SetTargetFPS(60);

    InitAudioDevice();
    SetMasterVolume(gSoundOn ? 1.0f : 0.0f);

    // initial screen size
    gScreenW = GetScreenWidth();
    gScreenH = GetScreenHeight();

    InitCars();
    InitMaps();
    LoadProgress();
    LoadAssets();

    if (MUS_BGM) {
        PlayMusicStream(M_BGM);
        SetMusicVolume(M_BGM, gSoundOn ? 0.6f : 0.0f);
    }

    while (!WindowShouldClose() && gState != STATE_EXIT)
    {
        // F11 -> toggle fullscreen on the fly
        if (IsKeyPressed(KEY_F11)) {
            if (IsWindowFullscreen()) {
                ToggleFullscreen();
                SetWindowSize(VIRTUAL_W, VIRTUAL_H);
            } else {
                ToggleFullscreen();
            }
        }

        // update cached size (resizable)
        gScreenW = GetScreenWidth();
        gScreenH = GetScreenHeight();

        // audio stream
        if (MUS_BGM) {
            UpdateMusicStream(M_BGM);
            SetMusicVolume(M_BGM, gSoundOn ? 0.6f : 0.0f);
        }

        // toast countdown
        if (toastTimer > 0) toastTimer--;

        BeginDrawing();
        switch (gState) {
            case STATE_MENU:       DrawMainMenu();     break;
            case STATE_SELECT:     DrawSelectScreen(); break;
            case STATE_SELECT_MAP: DrawSelectMap();    break;
            case STATE_GARAGE:     DrawGarage();       break;
            case STATE_SETTINGS:   DrawSettings();     break;
            case STATE_GAMEPLAY:   DrawGameplay();     break;
            case STATE_PAUSE:      DrawPause();        break;
            default: break;
        }
        EndDrawing();

        // escape behavior
        if (IsKeyPressed(KEY_ESCAPE))
        {
            if (gState == STATE_GAMEPLAY) gState = STATE_PAUSE;
            else if (gState == STATE_SELECT_MAP) gState = STATE_SELECT;
            else if (gState == STATE_SELECT || gState == STATE_GARAGE || gState == STATE_SETTINGS) gState = STATE_MENU;
        }
    }

    // end of program
    SaveProgress();
    UnloadAssets();
    CloseAudioDevice();
    CloseWindow();
    return 0;
}
