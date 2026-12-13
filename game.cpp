// Galactic Starfighter — an arcade space shooter written entirely in C++.
//
// Everything is here: game logic, enemy AI, collisions, and a small software
// 3D renderer (perspective projection, triangle rasterizer with a depth buffer,
// flat lighting and fog), plus a procedural neon floor, sprites and a pixel font.
// It draws every pixel into its own framebuffer; the web page only copies that
// buffer to the screen and passes in key presses.
//
// Compiled to WebAssembly with plain clang (no Emscripten, no standard library):
//   clang++ --target=wasm32 -O2 -nostdlib -fno-builtin -fno-exceptions -fno-rtti \
//           -mnontrapping-fptoint -Wl,--no-entry -o game.wasm game.cpp

typedef unsigned int u32;
typedef unsigned char u8;

#define EXPORT(name) extern "C" __attribute__((export_name(#name)))

// No standard library, so we provide the two memory helpers the compiler may call.
extern "C" void* memset(void* d, int c, unsigned long n) {
    u8* p = (u8*)d; while (n--) *p++ = (u8)c; return d;
}
extern "C" void* memcpy(void* d, const void* s, unsigned long n) {
    u8* a = (u8*)d; const u8* b = (const u8*)s; while (n--) *a++ = *b++; return d;
}

// ================================================================== math ====
static const float PI = 3.14159265f, TAU = 6.2831853f;
static inline float fabs_(float x) { return x < 0 ? -x : x; }
static inline float fmin_(float a, float b) { return a < b ? a : b; }
static inline float fmax_(float a, float b) { return a > b ? a : b; }
static inline float clampf(float x, float a, float b) { return x < a ? a : (x > b ? b : x); }
static inline float fsqrt(float x) { return __builtin_sqrtf(x); }   // native wasm instruction
static inline float ffloor(float x) { int i = (int)x; return (float)(x < (float)i ? i - 1 : i); }

static float fsin(float x) {   // fast sine approximation
    x -= TAU * ffloor(x / TAU);
    if (x > PI) x -= TAU;
    float y = 1.27323954f * x - 0.405284735f * x * fabs_(x);
    return 0.225f * (y * fabs_(y) - y) + y;
}
static inline float fcos(float x) { return fsin(x + PI / 2); }

struct V3 { float x, y, z; };
static inline V3 v3(float x, float y, float z) { V3 r = { x, y, z }; return r; }
static inline V3 add(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline V3 sub(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline V3 mul(V3 a, float s) { return v3(a.x * s, a.y * s, a.z * s); }
static inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline V3 cross(V3 a, V3 b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static inline V3 norm(V3 a) { float l = fsqrt(dot(a, a)); return l > 1e-6f ? mul(a, 1 / l) : a; }

struct M3 { float m[9]; };
// Rotation = yaw (around Y) * pitch (around X) * roll (around Z).
static M3 rotation(float yaw, float pitch, float roll) {
    float cy = fcos(yaw), sy = fsin(yaw), cp = fcos(pitch), sp = fsin(pitch), cr = fcos(roll), sr = fsin(roll);
    M3 r = {{ cy * cr + sy * sp * sr, -cy * sr + sy * sp * cr, sy * cp,
              cp * sr,                cp * cr,                -sp,
             -sy * cr + cy * sp * sr,  sy * sr + cy * sp * cr,  cy * cp }};
    return r;
}
static inline V3 apply(const M3& R, V3 v) {
    return v3(R.m[0] * v.x + R.m[1] * v.y + R.m[2] * v.z,
              R.m[3] * v.x + R.m[4] * v.y + R.m[5] * v.z,
              R.m[6] * v.x + R.m[7] * v.y + R.m[8] * v.z);
}

// ================================================================ random ====
static u32 seed = 2463534242u;
static u32 rnd() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static float frand() { return (float)(rnd() & 0xFFFFFF) / 16777216.0f; }
static float frange(float a, float b) { return a + (b - a) * frand(); }

// ================================================================ screen ====
static const int W = 480, H = 270;   // 16:9
static u32 fb[W * H];        // RGBA pixels, read directly by the page
static float zb[W * H];      // depth buffer (stores 1/depth; bigger = closer)
static u32 skybuf[W * H];    // pre-drawn sky with planet and stars

static inline u32 rgb(int r, int g, int b) {
    return 0xFF000000u | ((u32)b << 16) | ((u32)g << 8) | (u32)r;
}
static inline int R_(u32 c) { return c & 255; }
static inline int G_(u32 c) { return (c >> 8) & 255; }
static inline int B_(u32 c) { return (c >> 16) & 255; }
static inline u32 mix(u32 a, u32 b, float t) {
    t = clampf(t, 0, 1);
    return rgb((int)(R_(a) + (R_(b) - R_(a)) * t), (int)(G_(a) + (G_(b) - G_(a)) * t), (int)(B_(a) + (B_(b) - B_(a)) * t));
}
static inline void px(int x, int y, u32 c) {
    if ((unsigned)x < (unsigned)W && (unsigned)y < (unsigned)H) fb[y * W + x] = c;
}
static inline void blendPx(int x, int y, u32 c, float a) {
    if ((unsigned)x >= (unsigned)W || (unsigned)y >= (unsigned)H || a <= 0) return;
    fb[y * W + x] = mix(fb[y * W + x], c, a);
}
static inline void addPx(int x, int y, u32 c, float a) {   // additive light
    if ((unsigned)x >= (unsigned)W || (unsigned)y >= (unsigned)H || a <= 0) return;
    u32 d = fb[y * W + x];
    int r = R_(d) + (int)(R_(c) * a), g = G_(d) + (int)(G_(c) * a), b = B_(d) + (int)(B_(c) * a);
    fb[y * W + x] = rgb(r > 255 ? 255 : r, g > 255 ? 255 : g, b > 255 ? 255 : b);
}
static void rect(int x, int y, int w, int h, u32 c) {
    for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) px(i, j, c);
}

// ================================================================ camera ====
static const float F = 270;              // focal length in pixels
static const float CAM_PITCH = 0.12f;    // looking slightly down
static const float NEAR = 0.6f;
static const float FLOOR_Y = -5.5f;
static const float FOG_NEAR = 45, FOG_FAR = 175;
static float cosP, sinP;
static float camX = 0, camY = 3.4f, camZ = -14;
static float cxs = W / 2, cys = H / 2;   // screen centre (moves with screen shake)
static const u32 FOG = 0xFF6E2246;        // horizon colour: rgb(70,34,110)
static const V3 LIGHT = { -0.42f, 0.74f, -0.53f };

struct P2 { float x, y, iz; bool ok; };
static inline P2 project(V3 w) {
    float rx = w.x - camX, ry = w.y - camY, rz = w.z - camZ;
    float vy = ry * cosP + rz * sinP;
    float vz = -ry * sinP + rz * cosP;
    P2 p; p.ok = vz > NEAR;
    if (!p.ok) { p.x = p.y = p.iz = 0; return p; }
    p.iz = 1 / vz;
    p.x = cxs + F * rx * p.iz;
    p.y = cys - F * vy * p.iz;
    return p;
}
static inline float fogAt(float depth) { return clampf((depth - FOG_NEAR) / (FOG_FAR - FOG_NEAR), 0, 1); }

// ============================================================ rasterizer ====
// Fills a triangle with one colour, keeping only pixels nearer than what's there.
static void tri(const P2& a, const P2& b, const P2& c, u32 col) {
    float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    if (fabs_(area) < 1e-3f) return;
    float minx = fmin_(a.x, fmin_(b.x, c.x)), maxx = fmax_(a.x, fmax_(b.x, c.x));
    float miny = fmin_(a.y, fmin_(b.y, c.y)), maxy = fmax_(a.y, fmax_(b.y, c.y));
    if (maxx < 0 || maxy < 0 || minx > W - 1 || miny > H - 1) return;
    int x0 = (int)clampf(minx, 0, W - 1), x1 = (int)clampf(maxx, 0, W - 1);
    int y0 = (int)clampf(miny, 0, H - 1), y1 = (int)clampf(maxy, 0, H - 1);
    float inv = 1 / area;
    float A0 = -(c.y - b.y) * inv, A1 = -(a.y - c.y) * inv;
    for (int y = y0; y <= y1; y++) {
        float py = y + 0.5f, pxf = x0 + 0.5f;
        float w0 = ((c.x - b.x) * (py - b.y) - (c.y - b.y) * (pxf - b.x)) * inv;
        float w1 = ((a.x - c.x) * (py - c.y) - (a.y - c.y) * (pxf - c.x)) * inv;
        int i = y * W + x0;
        for (int x = x0; x <= x1; x++, i++, w0 += A0, w1 += A1) {
            float w2 = 1 - w0 - w1;
            if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;
            float iz = w0 * a.iz + w1 * b.iz + w2 * c.iz;
            if (iz > zb[i]) { zb[i] = iz; fb[i] = col; }
        }
    }
}

// ================================================================ meshes ====
struct Mesh { int nv, nt; V3 v[64]; int t[96][3]; u32 c[96]; };
static int addV(Mesh& m, float x, float y, float z) { m.v[m.nv] = v3(x, y, z); return m.nv++; }
static void addT(Mesh& m, int a, int b, int c, u32 col) {
    m.t[m.nt][0] = a; m.t[m.nt][1] = b; m.t[m.nt][2] = c; m.c[m.nt] = col; m.nt++;
}

static Mesh shipMesh[2], enemyMesh, starMesh, rockMesh[3], crateMesh[3], turretMesh, bossMesh;

// A box made of 12 triangles, centred on (cx, cy, cz) with size (sx, sy, sz).
static void addBox(Mesh& m, float cx, float cy, float cz, float sx, float sy, float sz, u32 col, u32 top) {
    int b = m.nv;
    for (int i = 0; i < 8; i++)
        addV(m, cx + ((i & 1) ? sx : -sx) / 2, cy + ((i & 2) ? sy : -sy) / 2, cz + ((i & 4) ? sz : -sz) / 2);
    static const int q[6][4] = { {0,2,6,4}, {1,5,7,3}, {0,4,5,1}, {2,3,7,6}, {0,1,3,2}, {4,6,7,5} };
    for (int f = 0; f < 6; f++) {
        u32 c = f == 3 ? top : col;
        addT(m, b + q[f][0], b + q[f][1], b + q[f][2], c);
        addT(m, b + q[f][0], b + q[f][2], b + q[f][3], c);
    }
}

// The player's ship. The scout is sleek and white; the heavy is armoured, with weapon pods.
static void buildShip(Mesh& m, bool heavy) {
    u32 hull = heavy ? rgb(150, 160, 176) : rgb(205, 214, 238), hull2 = heavy ? rgb(122, 132, 150) : rgb(170, 182, 215);
    u32 dark = heavy ? rgb(62, 68, 92) : rgb(78, 88, 130);
    u32 glass = heavy ? rgb(255, 196, 80) : rgb(80, 225, 255), accent = heavy ? rgb(255, 150, 40) : rgb(255, 80, 110);
    int nose = addV(m, 0, 0, 2.2f), lw = addV(m, -1.8f, -0.1f, -0.8f), rw = addV(m, 1.8f, -0.1f, -0.8f);
    int spine = addV(m, 0, 0.5f, -0.6f), belly = addV(m, 0, -0.35f, -0.6f);
    int tl = addV(m, -0.5f, 0, -1.2f), tr = addV(m, 0.5f, 0, -1.2f);
    int fin = addV(m, 0, 1.05f, -1.35f), finb = addV(m, 0, 0.3f, -1.3f);
    int cf = addV(m, 0, 0.42f, 0.55f), cl = addV(m, -0.3f, 0.46f, -0.2f), cr = addV(m, 0.3f, 0.46f, -0.2f);
    int cb = addV(m, 0, 0.64f, -0.45f);
    int lt = addV(m, -1.85f, 0.15f, -0.75f), rt = addV(m, 1.85f, 0.15f, -0.75f);   // wingtip fins
    addT(m, nose, lw, spine, hull);   addT(m, nose, spine, rw, hull);
    addT(m, nose, belly, lw, dark);   addT(m, nose, rw, belly, dark);
    addT(m, lw, tl, spine, hull2);    addT(m, lw, belly, tl, dark);
    addT(m, rw, spine, tr, hull2);    addT(m, rw, tr, belly, dark);
    addT(m, spine, tl, tr, dark);     addT(m, belly, tr, tl, dark);
    addT(m, spine, fin, finb, accent);
    addT(m, cf, cl, cb, glass);       addT(m, cf, cb, cr, glass);   addT(m, cl, cr, cb, glass);
    addT(m, lw, lt, tl, accent);      addT(m, rw, tr, rt, accent);
    if (heavy) {   // armoured weapon pods on each wing
        addBox(m, -1.15f, -0.12f, -0.2f, 0.42f, 0.42f, 1.9f, dark, hull2);
        addBox(m, 1.15f, -0.12f, -0.2f, 0.42f, 0.42f, 1.9f, dark, hull2);
    }
}

// The mega ship: a huge wedge-shaped carrier with swept wings, engines, a bridge and twin cannons. Faces -z.
static void buildBoss() {
    Mesh& m = bossMesh;
    u32 hull = rgb(118, 122, 142), hull2 = rgb(84, 88, 108), wing = rgb(150, 40, 64), eng = rgb(60, 62, 82);
    u32 bridge = rgb(178, 182, 198), gun = rgb(48, 48, 60), stripe = rgb(255, 150, 40);
    int nose = addV(m, 0, 0, -3), rt = addV(m, 0, 1.2f, 3), rb = addV(m, 0, -0.9f, 3), rl = addV(m, -2.2f, 0, 3), rr = addV(m, 2.2f, 0, 3);
    addT(m, nose, rl, rt, hull); addT(m, nose, rt, rr, hull); addT(m, nose, rb, rl, hull2); addT(m, nose, rr, rb, hull2);
    addT(m, rl, rb, rr, eng); addT(m, rl, rr, rt, eng);
    for (int s = -1; s <= 1; s += 2) {
        int a = addV(m, 1.4f * s, 0, -0.6f), b = addV(m, 6.2f * s, 1.3f, 2.4f), c = addV(m, 1.6f * s, 0, 2.9f);
        addT(m, a, b, c, wing);
        int d = addV(m, 2.0f * s, 0.12f, 0.2f), e = addV(m, 5.6f * s, 1.2f, 2.2f), f = addV(m, 2.0f * s, 0.12f, 0.5f);
        addT(m, d, e, f, stripe);
        addBox(m, 5.9f * s, 1.25f, 2.4f, 1.0f, 1.0f, 2.0f, eng, hull2);
        addBox(m, 1.1f * s, -0.55f, -1.2f, 0.32f, 0.32f, 2.2f, gun, gun);
    }
    addBox(m, 0, 1.45f, 1.9f, 1.3f, 1.1f, 1.5f, bridge, hull);
}

static void buildTurret() {
    Mesh& m = turretMesh;
    addBox(m, 0, 0, 0, 1.5f, 1.5f, 1.5f, rgb(74, 78, 96), rgb(96, 100, 120));
    addBox(m, 0, 0.1f, -1.2f, 0.36f, 0.36f, 1.6f, rgb(40, 40, 52), rgb(60, 60, 74));
    addBox(m, 0, 0.82f, 0, 1.0f, 0.18f, 1.0f, rgb(255, 150, 40), rgb(255, 170, 70));
}

// Supply crates: red holds a bomb, green an armour kit, gold a power-up.
static void buildCrates() {
    u32 side[3] = { rgb(200, 52, 52), rgb(48, 170, 92), rgb(228, 178, 40) };
    u32 top[3]  = { rgb(255, 120, 100), rgb(130, 235, 160), rgb(255, 232, 130) };
    for (int i = 0; i < 3; i++) {
        addBox(crateMesh[i], 0, 0, 0, 1.4f, 1.4f, 1.4f, side[i], top[i]);
        addBox(crateMesh[i], 0, 0, 0, 1.55f, 0.3f, 1.55f, rgb(40, 40, 52), rgb(60, 60, 74));   // band round the middle
    }
}

static void buildEnemy() {
    // A spinning X-shaped drone that faces you: a pointed core with four bladed arms.
    Mesh& m = enemyMesh;
    u32 core = rgb(200, 44, 80), core2 = rgb(150, 32, 66), blade = rgb(255, 84, 200), claw = rgb(120, 34, 92);
    int nose = addV(m, 0, 0, -1.6f), back = addV(m, 0, 0, 1.0f);
    int ring[4] = { addV(m, 1.0f, 0, 0), addV(m, 0, 1.0f, 0), addV(m, -1.0f, 0, 0), addV(m, 0, -1.0f, 0) };
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) % 4;
        addT(m, nose, ring[i], ring[j], (i & 1) ? core : core2);
        addT(m, back, ring[j], ring[i], core2);
    }
    for (int i = 0; i < 4; i++) {
        float a = PI / 4 + i * PI / 2, dx = fcos(a), dy = fsin(a);
        float px = -dy, py = dx;   // sideways, so each blade is wide when seen from the front
        int b0 = addV(m, dx * 0.6f + px * 0.45f, dy * 0.6f + py * 0.45f, 0.1f);
        int b1 = addV(m, dx * 0.6f - px * 0.45f, dy * 0.6f - py * 0.45f, 0.1f);
        int tip = addV(m, dx * 2.5f + px * 0.25f, dy * 2.5f + py * 0.25f, 0.5f);
        int hook = addV(m, dx * 2.2f - px * 0.35f, dy * 2.2f - py * 0.35f, -1.0f);
        addT(m, b0, b1, tip, blade);
        addT(m, b1, hook, tip, claw);
    }
}

static void buildStar() {
    Mesh& m = starMesh;
    u32 gold = rgb(255, 200, 50), light = rgb(255, 236, 150);
    int front = addV(m, 0, 0, 0.4f), back = addV(m, 0, 0, -0.4f);
    int rim[10];
    for (int i = 0; i < 10; i++) {
        float a = i * PI / 5 + PI / 2, r = (i & 1) ? 0.42f : 1.0f;
        rim[i] = addV(m, fcos(a) * r, fsin(a) * r, 0);
    }
    for (int i = 0; i < 10; i++) {
        int j = (i + 1) % 10;
        addT(m, front, rim[i], rim[j], (i & 1) ? gold : light);
        addT(m, back, rim[j], rim[i], (i & 1) ? light : gold);
    }
}

static void buildRock(Mesh& m) {   // a lumpy icosahedron
    const float t = 1.618034f;
    float base[12][3] = { {-1,t,0},{1,t,0},{-1,-t,0},{1,-t,0},{0,-1,t},{0,1,t},{0,-1,-t},{0,1,-t},{t,0,-1},{t,0,1},{-t,0,-1},{-t,0,1} };
    for (int i = 0; i < 12; i++) {
        V3 v = mul(norm(v3(base[i][0], base[i][1], base[i][2])), frange(0.72f, 1.15f));
        addV(m, v.x, v.y, v.z);
    }
    static const int f[20][3] = { {0,11,5},{0,5,1},{0,1,7},{0,7,10},{0,10,11},{1,5,9},{5,11,4},{11,10,2},{10,7,6},{7,1,8},
                                  {3,9,4},{3,4,2},{3,2,6},{3,6,8},{3,8,9},{4,9,5},{2,4,11},{6,2,10},{8,6,7},{9,8,1} };
    for (int i = 0; i < 20; i++) {
        int s = (int)frange(-18, 18);
        addT(m, f[i][0], f[i][1], f[i][2], rgb(138 + s, 94 + s, 74 + s));
    }
}

static V3 wv[64];
static P2 pv[64];
// Draws a mesh at pos with a given size and rotation. emissive brightens it; white = hit flash.
static void drawMesh(const Mesh& m, V3 pos, float scale, float yaw, float pitch, float roll, float emissive, bool white) {
    M3 R = rotation(yaw, pitch, roll);
    for (int i = 0; i < m.nv; i++) {
        wv[i] = add(pos, apply(R, mul(m.v[i], scale)));
        pv[i] = project(wv[i]);
    }
    V3 cam = v3(camX, camY, camZ);
    for (int k = 0; k < m.nt; k++) {
        int a = m.t[k][0], b = m.t[k][1], c = m.t[k][2];
        if (!pv[a].ok || !pv[b].ok || !pv[c].ok) continue;
        V3 n = cross(sub(wv[b], wv[a]), sub(wv[c], wv[a]));
        float len = fsqrt(dot(n, n));
        if (len < 1e-6f) continue;
        n = mul(n, 1 / len);
        V3 centre = mul(add(add(wv[a], wv[b]), wv[c]), 1.0f / 3);
        if (dot(n, sub(cam, centre)) < 0) n = mul(n, -1);   // light the side we can see
        float light = 0.34f + 0.8f * fmax_(0, dot(n, LIGHT)) + emissive;
        u32 col;
        if (white) col = rgb(255, 250, 240);
        else {
            u32 base = m.c[k];
            int r = (int)(R_(base) * light), g = (int)(G_(base) * light), bl = (int)(B_(base) * light);
            col = rgb(r > 255 ? 255 : r, g > 255 ? 255 : g, bl > 255 ? 255 : bl);
            float depth = 3.0f / (pv[a].iz + pv[b].iz + pv[c].iz);
            col = mix(col, FOG, fogAt(depth));
        }
        tri(pv[a], pv[b], pv[c], col);
    }
}

// ============================================================ billboards ====
// A soft round glow at a 3D point (worldR = radius in world units).
static void glow(V3 p, float worldR, u32 col, float strength, bool depthTest) {
    P2 q = project(p);
    if (!q.ok) return;
    float r = clampf(worldR * F * q.iz, 0.8f, 70);
    float fade = 1 - fogAt(1 / q.iz) * 0.8f;
    int x0 = (int)clampf(q.x - r, 0, W - 1), x1 = (int)clampf(q.x + r, 0, W - 1);
    int y0 = (int)clampf(q.y - r, 0, H - 1), y1 = (int)clampf(q.y + r, 0, H - 1);
    float ir2 = 1 / (r * r);
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
        float dx = x + 0.5f - q.x, dy = y + 0.5f - q.y;
        float d = (dx * dx + dy * dy) * ir2;
        if (d >= 1) continue;
        if (depthTest && q.iz < zb[y * W + x]) continue;
        float a = (1 - d); a *= a * strength * fade;
        addPx(x, y, col, a);
    }
}

// A glowing line between two 3D points (lasers, speed dust).
static void line3(V3 p0, V3 p1, u32 col, float strength, bool depthTest) {
    P2 a = project(p0), b = project(p1);
    if (!a.ok || !b.ok) return;
    float dx = b.x - a.x, dy = b.y - a.y;
    int n = (int)clampf(fmax_(fabs_(dx), fabs_(dy)), 1, 300);
    bool thick = F * a.iz * 0.12f > 1.2f;
    float fade = 1 - fogAt(1 / a.iz) * 0.85f;
    for (int i = 0; i <= n; i++) {
        float t = (float)i / n;
        int x = (int)(a.x + dx * t), y = (int)(a.y + dy * t);
        if ((unsigned)x >= (unsigned)W || (unsigned)y >= (unsigned)H) continue;
        float iz = a.iz + (b.iz - a.iz) * t;
        if (depthTest && iz < zb[y * W + x]) continue;
        addPx(x, y, col, strength * fade);
        if (thick) { addPx(x + 1, y, col, strength * fade * 0.6f); addPx(x - 1, y, col, strength * fade * 0.3f); }
    }
}

// A dark blob on the floor under an object, so you can judge where it is.
static void shadow(float x, float z, float r) {
    P2 q = project(v3(x, FLOOR_Y, z));
    if (!q.ok) return;
    float rx = r * F * q.iz, ry = rx * clampf((camY - FLOOR_Y) / (z - camZ + 1), 0.15f, 0.6f);
    if (rx < 1) return;
    float fade = 0.55f * (1 - fogAt(1 / q.iz));
    int x0 = (int)clampf(q.x - rx, 0, W - 1), x1 = (int)clampf(q.x + rx, 0, W - 1);
    int y0 = (int)clampf(q.y - ry, 0, H - 1), y1 = (int)clampf(q.y + ry, 0, H - 1);
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
        float dx = (x + 0.5f - q.x) / rx, dy = (y + 0.5f - q.y) / ry;
        float d = dx * dx + dy * dy;
        if (d < 1) blendPx(x, y, rgb(12, 4, 26), fade * (1 - d));
    }
}

// ========================================================= sprites/font ====
static const char* HEART[] = { ".rr.rr.", "rRrrrrr", "rrrrrrr", ".rrrrr.", "..rrr..", "...r..." };
static void heartSprite(int x, int y, int s, float depthIz) {
    for (int j = 0; j < 6; j++) for (int i = 0; i < 7; i++) {
        char ch = HEART[j][i];
        if (ch == '.') continue;
        u32 c = ch == 'R' ? rgb(255, 190, 200) : rgb(245, 60, 95);
        for (int b = 0; b < s; b++) for (int a = 0; a < s; a++) {
            int X = x + i * s + a, Y = y + j * s + b;
            if ((unsigned)X >= (unsigned)W || (unsigned)Y >= (unsigned)H) continue;
            if (depthIz > 0 && depthIz < zb[Y * W + X]) continue;
            fb[Y * W + X] = c;
        }
    }
}

static u32 glyph(char c) {   // 3x5 pixel font, packed as 15 bits
    switch (c) {
        case 'A': return 0b010101111101101; case 'B': return 0b110101110101110;
        case 'C': return 0b011100100100011; case 'D': return 0b110101101101110;
        case 'E': return 0b111100110100111; case 'F': return 0b111100110100100;
        case 'G': return 0b011100101101011; case 'H': return 0b101101111101101;
        case 'I': return 0b111010010010111; case 'J': return 0b001001001101010;
        case 'K': return 0b101101110101101; case 'L': return 0b100100100100111;
        case 'M': return 0b101111111101101; case 'N': return 0b110101101101101;
        case 'O': return 0b010101101101010; case 'P': return 0b110101110100100;
        case 'R': return 0b110101110101101; case 'S': return 0b011100010001110;
        case 'T': return 0b111010010010010; case 'U': return 0b101101101101111;
        case 'V': return 0b101101101101010; case 'W': return 0b101101111111101;
        case 'X': return 0b101101010101101; case 'Y': return 0b101101010010010;
        case '0': return 0b111101101101111; case '1': return 0b010110010010111;
        case '2': return 0b110001010100111; case '3': return 0b110001010001110;
        case '4': return 0b101101111001001; case '5': return 0b111100110001110;
        case '6': return 0b011100111101111; case '7': return 0b111001010010010;
        case '8': return 0b111101111101111; case '9': return 0b111101111001110;
        case '!': return 0b010010010000010; case ':': return 0b000010000010000;
        case '+': return 0b000010111010000; case '/': return 0b001001010100100;
        case 'Q': return 0b010101101110011; case 'Z': return 0b111001010100111;
        case '-': return 0b000000111000000; case '.': return 0b000000000000010;
        case '%': return 0b101001010100101; case '\'': return 0b010010000000000;
        case ',': return 0b000000000010100; case '>': return 0b100010001010100;
        case '<': return 0b001010100010001; case '(': return 0b010100100100010;
        case ')': return 0b010001001001010;
    }
    return 0;
}
static int textWidth(const char* s, int scale) {
    int n = 0; while (s[n]) n++;
    return n ? n * 4 * scale - scale : 0;
}
static void text(const char* s, int x, int y, int scale, u32 c) {
    for (int pass = 0; pass < 2; pass++) {
        u32 col = pass == 0 ? rgb(10, 6, 26) : c;
        int off = pass == 0 ? (scale > 1 ? scale : 1) : 0;
        for (int k = 0; s[k]; k++) {
            u32 g = glyph(s[k]);
            for (int row = 0; row < 5; row++)
                for (int cl = 0; cl < 3; cl++)
                    if (g & (1u << (14 - (row * 3 + cl))))
                        rect(x + off + (k * 4 + cl) * scale, y + off + row * scale, scale, scale, col);
        }
    }
}
static void textAt(const char* s, int cx, int y, int scale, u32 c) { text(s, cx - textWidth(s, scale) / 2, y, scale, c); }
static void textCentered(const char* s, int y, int scale, u32 c) { textAt(s, W / 2, y, scale, c); }
static const char* withNumber(char* out, const char* label, int n) {
    int i = 0; while (*label) out[i++] = *label++;
    char tmp[12]; int t = 0;
    if (n == 0) tmp[t++] = '0';
    while (n > 0) { tmp[t++] = (char)('0' + n % 10); n /= 10; }
    while (t) out[i++] = tmp[--t];
    out[i] = 0; return out;
}

// ============================================================= sound ====
// A tiny chiptune synthesizer: every sound effect and the music are generated
// here, sample by sample. The page only sends these samples to the speakers.
enum Wave { SQUARE, SAW, TRI, NOISE };
struct Voice { bool on, music; Wave wave; float f0, f1, dur, t, vol, phase, delay, noise; };
static const int MAX_VOICES = 32, AUDIO_BUF = 4096;
static Voice voices[MAX_VOICES];
static float audioOut[AUDIO_BUF];
static float sampleRate = 44100, lowpass = 0;
static float midiHz[128];
static bool musicOn = false, makingMusic = false;
static float sfxVolume = 1, musicVolume = 1;
static double musicPos = 0;   // in sequencer steps

// Starts a sound: a wave sliding from f0 to f1 Hz over dur seconds, after an optional delay.
static void sound(Wave w, float f0, float f1, float dur, float vol, float delay = 0) {
    int pick = 0; float oldest = -1;
    for (int i = 0; i < MAX_VOICES; i++) {
        if (!voices[i].on) { pick = i; oldest = -2; break; }
        float age = voices[i].t / voices[i].dur;
        if (age > oldest) { oldest = age; pick = i; }   // all busy: replace the most finished one
    }
    Voice& v = voices[pick];
    v.on = true; v.wave = w; v.f0 = f0; v.f1 = f1; v.dur = dur; v.t = 0; v.vol = vol;
    v.phase = 0; v.delay = delay; v.noise = 0; v.music = makingMusic;
}

static float voiceSample(Voice& v, float dt) {
    if (v.delay > 0) { v.delay -= dt; return 0; }
    float k = v.t / v.dur;
    if (k >= 1) { v.on = false; return 0; }
    float f = v.f0 + (v.f1 - v.f0) * k;
    v.phase += f * dt;
    if (v.phase >= 1) { v.phase -= (float)(int)v.phase; v.noise = frand() * 2 - 1; }
    float s;
    switch (v.wave) {
        case SQUARE: s = v.phase < 0.5f ? 1.0f : -1.0f; break;
        case SAW:    s = v.phase * 2 - 1; break;
        case TRI:    s = v.phase < 0.5f ? v.phase * 4 - 1 : 3 - v.phase * 4; break;
        default:     s = v.noise; break;
    }
    float env = v.t < 0.004f ? v.t / 0.004f : (1 - k) * (1 - k);   // quick attack, smooth fade
    v.t += dt;
    return s * env * v.vol;
}

// Music: a 32-step synthwave bassline with hi-hats, in A minor.
static const u8 BASS[32] = { 33,33,45,33, 33,45,33,45, 29,29,41,29, 29,41,29,41,
                             36,36,48,36, 36,48,36,48, 31,31,43,31, 31,43,38,43 };
static const u8 LEAD[32] = { 69,0,0,72, 0,0,76,0, 77,0,0,76, 0,72,0,0,
                             72,0,0,76, 0,0,79,0, 79,0,0,77, 0,76,0,74 };
static void musicStep(int step) {
    int i = step & 31;
    sound(SAW, midiHz[BASS[i]], midiHz[BASS[i]], 0.2f, 0.16f);
    if ((step & 1) == 0) sound(NOISE, 9000, 9000, 0.04f, 0.035f);
    if ((step & 7) == 4) sound(NOISE, 2500, 1200, 0.12f, 0.06f);   // snare-ish on the off beat
    if (LEAD[i] && (step & 32)) sound(TRI, midiHz[LEAD[i]], midiHz[LEAD[i]], 0.28f, 0.07f);   // melody every other bar
}

// --- sound effects used by the game
static void sfxEnemyShot()  { sound(SAW, 720, 180, 0.22f, 0.08f); }
static void sfxRockHit()    { sound(NOISE, 3000, 1500, 0.05f, 0.08f); }
static void sfxEnemyHit()   { sound(SQUARE, 300, 200, 0.06f, 0.07f); sound(NOISE, 4000, 2000, 0.05f, 0.06f); }
static void sfxBoom(bool big) {
    sound(NOISE, big ? 900 : 1500, 80, big ? 0.8f : 0.45f, big ? 0.3f : 0.22f);
    sound(SQUARE, big ? 120 : 180, 40, big ? 0.5f : 0.3f, big ? 0.12f : 0.08f);
}
static void sfxStar(int combo) {   // pitch climbs as your combo grows
    int n = 76 + (combo > 12 ? 12 : combo);
    sound(TRI, midiHz[n], midiHz[n], 0.09f, 0.16f);
    sound(TRI, midiHz[n + 7], midiHz[n + 7], 0.14f, 0.14f, 0.06f);
}
static void sfxHeart() { for (int i = 0; i < 4; i++) sound(TRI, midiHz[72 + i * 4], midiHz[72 + i * 4], 0.16f, 0.15f, i * 0.07f); }
static void sfxHurt()  { sound(NOISE, 1200, 100, 0.5f, 0.28f); sound(SQUARE, 220, 55, 0.45f, 0.14f); }
static void sfxWarn()  { sound(SQUARE, 880, 880, 0.08f, 0.05f); sound(SQUARE, 660, 660, 0.1f, 0.05f, 0.1f); }
static void sfxDive()  { sound(SAW, 300, 1100, 0.6f, 0.06f); }
static void sfxStart() { for (int i = 0; i < 4; i++) sound(SQUARE, midiHz[69 + i * 5], midiHz[69 + i * 5], 0.12f, 0.07f, i * 0.07f); }
static void sfxWeapon(int w) {
    if (w == 0) sound(SQUARE, 2200, 900, 0.04f, 0.03f);
    else if (w == 1) sound(SQUARE, 1500, 420, 0.08f, 0.05f);
    else if (w == 2) { sound(SAW, 1100, 300, 0.18f, 0.07f); sound(TRI, 2200, 600, 0.12f, 0.05f); }
    else { sound(NOISE, 700, 80, 0.3f, 0.14f); sound(SQUARE, 140, 40, 0.25f, 0.1f); }
}
static void sfxOverheat() { sound(SQUARE, 420, 110, 0.35f, 0.07f); sound(SQUARE, 420, 110, 0.35f, 0.06f, 0.4f); }
static void sfxRoll()     { sound(NOISE, 2200, 400, 0.4f, 0.05f); sound(TRI, 300, 900, 0.35f, 0.06f); }
static void sfxDeflect()  { sound(TRI, 1800, 2600, 0.09f, 0.12f); sound(SQUARE, 1300, 1300, 0.05f, 0.05f); }
static void sfxBomb()     { sound(NOISE, 600, 40, 1.4f, 0.35f); sound(SAW, 90, 30, 1.1f, 0.18f); }
static void sfxItemGet()  { for (int i = 0; i < 3; i++) sound(TRI, midiHz[79 + i * 5], midiHz[79 + i * 5], 0.1f, 0.12f, i * 0.05f); }
static void sfxUseItem()  { sound(SQUARE, 600, 1300, 0.16f, 0.06f); sound(TRI, 900, 1800, 0.2f, 0.08f, 0.05f); }
static void sfxBossAlert(){ for (int i = 0; i < 3; i++) sound(SAW, 440, 660, 0.32f, 0.08f, i * 0.42f); }
static void sfxTurretShot(){ sound(SQUARE, 520, 240, 0.1f, 0.045f); }
static void sfxBossShot() { sound(SAW, 320, 110, 0.3f, 0.08f); }
static void sfxWaypoint() { static const int n[5] = { 72, 76, 79, 84, 88 }; for (int i = 0; i < 5; i++) sound(i == 4 ? TRI : SQUARE, midiHz[n[i]], midiHz[n[i]], i == 4 ? 0.5f : 0.12f, 0.07f, i * 0.1f); }
static void sfxTrench()   { sound(NOISE, 300, 3000, 1.0f, 0.1f); sound(SAW, 60, 120, 1.0f, 0.08f); }
static void sfxBoost()    { sound(NOISE, 200, 2400, 0.6f, 0.12f); sound(SAW, 70, 160, 0.6f, 0.08f); }
static void sfxClick()    { sound(SQUARE, 1000, 1000, 0.03f, 0.035f); }
static void sfxSwitch()   { sound(TRI, 700, 1100, 0.06f, 0.08f); }
static void sfxPowerUp()  { for (int i = 0; i < 6; i++) sound(SQUARE, midiHz[67 + i * 3], midiHz[67 + i * 3], 0.07f, 0.05f, i * 0.04f); }
static void sfxGameOver() {
    static const int notes[5] = { 69, 65, 62, 57, 45 };
    for (int i = 0; i < 5; i++) sound(i == 4 ? SAW : SQUARE, midiHz[notes[i]], midiHz[notes[i]] * (i == 4 ? 0.5f : 1), i == 4 ? 1.0f : 0.22f, 0.1f, 0.25f + i * 0.2f);
}

// ============================================================ game state ====
enum Mode { TITLE, PLAY, OVER, PAUSED };
enum Kind { K_STAR, K_ROCK, K_HEART, K_CRATE };
enum { IN_LEFT = 1, IN_RIGHT = 2, IN_FIRE = 4, IN_UP = 8, IN_DOWN = 16, IN_BOOST = 32 };
enum { ITEM_BOMB, ITEM_ARMOR, ITEM_POWER };

// Events the page turns into A.L.I.C.E. callouts.
enum Ev { EV_LAUNCH = 1, EV_ENEMY_ARRIVE, EV_ENEMY_DOWN, EV_FIRST_KILL, EV_HIT, EV_ARMOR_LOW, EV_OVERHEAT,
          EV_TRENCH_IN, EV_TRENCH_OUT, EV_BOSS_IN, EV_BOSS_DOWN, EV_WAYPOINT, EV_ITEM_GET, EV_ITEM_USE,
          EV_DEFLECT, EV_GAME_OVER, EV_POWER_END, EV_TURRET_DOWN, EV_COMBO, EV_ENEMY_DIVE, EV_NO_ITEM,
          EV_AP_ON, EV_AP_OFF, EV_WEAPON, EV_THROTTLE, EV_ROLL };
static int evBuf[64][2], evCount = 0;
static void event(int code, int arg = 0) {
    if (evCount < 64) { evBuf[evCount][0] = code; evBuf[evCount][1] = arg; evCount++; }
}

struct Weapon { const char* name; const char* desc; float cd, heat, speed, dmg; u32 col; };
static const Weapon WEAPONS[4] = {
    { "VULCAN",       "RAPID / LOW DAMAGE",    0.07f,  5, 240, 0.5f, 0xFFA0F5FF },
    { "PULSE RIFLE",  "STANDARD OUTPUT",       0.14f, 12, 220, 1.0f, 0xFF5E4DFF },
    { "NOVA BEAM",    "HIGH YIELD / CYAN CHARGE", 0.26f, 22, 250, 2.2f, 0xFFFFE08F },
    { "HEAVY CANNON", "SPLASH / SLOW RELOAD",  0.46f, 34, 150, 3.5f, 0xFF2EB0FF },
};
static inline bool near3_(float dx, float dy, float dz, float r) { return dx * dx + dy * dy + dz * dz < r * r; }
// Settings from the pause menu.
static float optPixelHud = 1, optShake = 1, optFlash = 1, optParticles = 1, optDust = 1, optReticle = 1, optInvertY = 0, optTouchFire = 1, optCamFollow = 1;
static int optDifficulty = 1;
static float diffDamage() { return optDifficulty == 0 ? 0.6f : (optDifficulty == 2 ? 1.4f : 1.0f); }
static float diffFire() { return optDifficulty == 0 ? 1.35f : (optDifficulty == 2 ? 0.8f : 1.0f); }
static const char* ITEM_NAME[3] = { "BOMB", "ARMOR KIT", "POWER-UP" };

// The journey: each leg flies to the next body. A mega ship guards every arrival in combat mode.
struct Waypoint { const char* name; const char* dist; u32 c1, c2; int star; float size; int rings; };
static const int NUM_WP = 18;
static const Waypoint WP[NUM_WP] = {
    { "MERCURY",          "0.39 AU",  0xFF6E7C8C, 0xFFA8B4C4, 0, 0.55f, 0 },
    { "VENUS",            "0.72 AU",  0xFF7AC6E6, 0xFFB4E6F6, 0, 0.8f,  0 },
    { "EARTH",            "1.00 AU",  0xFFC8783C, 0xFF5AA046, 0, 0.85f, 0 },
    { "MARS",             "1.52 AU",  0xFF3C50C0, 0xFF6482E6, 0, 0.65f, 0 },
    { "ASTEROID BELT",    "2.8 AU",   0xFF5A646E, 0xFF8C96A0, 0, 0.4f,  0 },
    { "JUPITER",          "5.20 AU",  0xFF6496C8, 0xFFBED2E6, 0, 1.25f, 0 },
    { "SATURN",           "9.58 AU",  0xFF6EAADC, 0xFFB4D7F0, 0, 1.1f,  1 },
    { "URANUS",           "19.2 AU",  0xFFDCDC8C, 0xFFF0F0C8, 0, 0.9f,  1 },
    { "NEPTUNE",          "30.1 AU",  0xFFD27832, 0xFFF0A05A, 0, 0.9f,  0 },
    { "KUIPER BELT",      "50 AU",    0xFFC8BEAA, 0xFFF0E6DC, 0, 0.4f,  0 },
    { "OORT CLOUD",       "5,000 AU", 0xFFD2C8B4, 0xFFFFF5E6, 0, 0.35f, 0 },
    { "PROXIMA CENTAURI", "4.24 LY",  0xFF3C50FF, 0xFF96AAFF, 1, 0.7f,  0 },
    { "ALPHA CENTAURI",   "4.37 LY",  0xFF64DCFF, 0xFFD2F5FF, 1, 1.0f,  0 },
    { "BARNARD'S STAR",   "5.96 LY",  0xFF4664FF, 0xFFA0B4FF, 1, 0.6f,  0 },
    { "WOLF 359",         "7.86 LY",  0xFF5A50FF, 0xFFAAA0FF, 1, 0.55f, 0 },
    { "SIRIUS",           "8.60 LY",  0xFFFFE6D2, 0xFFFFFFFF, 1, 1.2f,  0 },
    { "EPSILON ERIDANI",  "10.5 LY",  0xFF468CFF, 0xFFAAD2FF, 1, 0.8f,  0 },
    { "ROSS 128",         "11.0 LY",  0xFF4664F0, 0xFF96AAFF, 1, 0.6f,  0 },
};
static const Waypoint& wp(int i) { return WP[i < NUM_WP ? i : NUM_WP - 1]; }

struct Thing    { bool on, big; Kind kind; float x, y, z, vx, vy, extra, ax, ay, az, sx, sy, sz, flash, hp; int variant; };
struct Laser    { bool on; float x, y, z; int w; };
struct Enemy    { bool on; int state; float hp, x, y, z, vx, baseX, baseY, targetZ, phase, fireT, stateT, flash; };
struct Turret   { bool on; int side; float y, z, hp, fireT, flash; };
struct Shot     { bool on; int kind; float x, y, z, vx, vy, vz, dmg; };
struct Particle { bool on; float x, y, z, vx, vy, vz, life, max; u32 c; };
struct Dust     { float x, y, z; };
struct Boss     { bool on; int state, pattern, burst; float x, y, z, hp, maxHp, t, attackT, burstT, flash, dieT, dieFx; };

static const int MAX_THINGS = 56, MAX_LASERS = 60, MAX_ENEMIES = 5, MAX_TURRETS = 12, MAX_SHOTS = 60, MAX_PARTS = 500, NUM_DUST = 60;
static const float SPAWN_Z = 155, MAX_X = 9, MIN_Y = -3.2f, MAX_Y = 3.6f, PLAYER_R = 0.9f;
static const float WALL_X = 10.6f, CEIL_Y = 7.0f, LEG_LEN = 2600;
static const float ROLL_DUR = 0.7f, ROLL_CD = 1.25f, ROLL_DASH = 7.0f;

static Thing things[MAX_THINGS];
static Laser lasers[MAX_LASERS];
static Enemy enemies[MAX_ENEMIES];
static Turret turrets[MAX_TURRETS];
static Shot shots[MAX_SHOTS];
static Particle parts[MAX_PARTS];
static Dust dust[NUM_DUST];
static Boss boss;

static Mode mode = TITLE;
static int shipType = 0, combatMode = 1, autopilot = 0;
static float plX = 0, plY = 0, plVX = 0, plVY = 0, plRoll = 0, plPitch = 0;
static int score = 0, best = 0, combo = 0, gunSide = 1, kills = 0, weapon = 1;
// Throttle: the pilot sets a target (0..1); the engines ease toward it. Presets: stop, cruise, fast, warp.
static const float PRESETS[4] = { 0, 0.35f, 0.65f, 1.0f };
static float throttleSet = 0.35f, throttleNow = 0.35f, boostFuel = 1, boostDelay = 0;
static bool boosting = false;
static int items[3], legIndex = 0, farthest = -1;
static float armor = 100, maxArmor = 100, heat = 0;
static bool overheated = false, firstKill = false, lowWarned = false, bossSpawned = false, inTrench = false;
static float playTime = 0, spawnTimer = 0, enemyTimer = 0, turretTimer = 0, modeTimer = 0, scrollZ = 0, travel = 0, legStart = 0;
static float shake = 0, flash = 0, bombFlash = 0, invuln = 0, clock = 0, fireCooldown = 0, muzzleL = 0, muzzleR = 0, powerT = 0;
static bool rollOn = false; static int rollDir = 0; static float rollT = 0, rollCD = 0;
static int prevInput = 0;
static bool newBest = false, touchOn = false;
static float touchX = 0, touchY = 0;
static float padX = 0, padY = 0; static bool padOn = false;   // analog stick, -1..1
// autopilot
static int apKind = 0; static float apRange = 0, apItemCD = 0, apWeaponCD = 0; static bool apCooling = false;
// on-screen messages
static char bannerA[32], bannerB[40], msgText[40];
static float bannerT = 0, msgT = 0; static u32 bannerCol = 0, msgCol = 0;

static void copyText(char* d, const char* s, int max) { int i = 0; while (s && s[i] && i < max - 1) { d[i] = s[i]; i++; } d[i] = 0; }
static void banner(const char* a, const char* b, u32 c, float t = 2.6f) { copyText(bannerA, a, 32); copyText(bannerB, b, 40); bannerCol = c; bannerT = t; }
static void message(const char* a, u32 c) { copyText(msgText, a, 40); msgCol = c; msgT = 1.3f; }

static float legProgress() { return clampf((travel - legStart) / LEG_LEN, 0, 1); }
static float trenchA() { return legStart + LEG_LEN * 0.30f; }
static float trenchB() { return legStart + LEG_LEN * 0.62f; }
static float shipSpeed() { return shipType == 1 ? 12.0f : 16.0f; }
static float dmgMul() { return shipType == 1 ? 1.4f : 1.0f; }
static float worldSpeed() {
    if (mode != PLAY && mode != PAUSED) return 40;
    float base = 46 + fmin_(legIndex * 3.0f + playTime * 0.12f, 44);
    float t = throttleNow;
    float mul = t <= 0.35f ? 0.15f + t / 0.35f * 0.85f : 1.0f + (t - 0.35f) / 0.65f * 0.7f;   // stop 0.15x, cruise 1x, warp 1.7x
    if (boosting) mul *= 1.6f;
    if (powerT > 0) mul *= 1.5f;
    return base * mul;
}
static int multiplier() { int m = 1 + combo / 5; return m > 5 ? 5 : m; }

static void burst(V3 p, int n, u32 c, float speed) {
    n = (int)(n * optParticles + 0.5f);
    for (int k = 0; k < MAX_PARTS && n > 0; k++) {
        if (parts[k].on) continue;
        Particle& q = parts[k];
        q.on = true; q.x = p.x; q.y = p.y; q.z = p.z; q.c = c;
        V3 d = norm(v3(frange(-1, 1), frange(-1, 1), frange(-1, 1)));
        float s = frange(0.3f, 1) * speed;
        q.vx = d.x * s; q.vy = d.y * s; q.vz = d.z * s;
        q.max = q.life = frange(0.35f, 0.9f);
        n--;
    }
}

static void fireShot(V3 from, float speed, float dmg, int kind, float aimDX = 0) {
    V3 dir = norm(sub(v3(plX + aimDX, plY, 0), from));
    for (int s = 0; s < MAX_SHOTS; s++) if (!shots[s].on) {
        Shot& q = shots[s];
        q.on = true; q.kind = kind; q.dmg = dmg;
        q.x = from.x; q.y = from.y; q.z = from.z;
        q.vx = dir.x * speed; q.vy = dir.y * speed; q.vz = dir.z * speed;
        return;
    }
}

// ------------------------------------------------------------- spawning ----
static void spawnThing() {
    for (int k = 0; k < MAX_THINGS; k++) {
        if (things[k].on) continue;
        Thing& t = things[k];
        bool belt = legIndex == 4 || legIndex == 9;
        float rockChance = fmin_(0.28f + legIndex * 0.02f + (belt ? 0.2f : 0), 0.62f);
        float r = frand();
        if (r < 0.065f) t.kind = K_CRATE;
        else if (armor < maxArmor && r < 0.09f) t.kind = K_HEART;
        else if (r < 0.09f + rockChance) t.kind = K_ROCK;
        else t.kind = K_STAR;
        t.on = true;
        t.x = frange(-MAX_X, MAX_X); t.y = frange(MIN_Y, MAX_Y); t.z = SPAWN_Z;
        t.vx = t.kind == K_ROCK ? frange(-1.5f, 1.5f) : 0;
        t.vy = t.kind == K_ROCK ? frange(-0.6f, 0.6f) : 0;
        t.extra = t.kind == K_ROCK ? frange(0, 20) : 0;
        t.ax = frange(0, TAU); t.ay = frange(0, TAU); t.az = frange(0, TAU);
        t.sx = frange(-1.5f, 1.5f); t.sy = frange(-1.5f, 1.5f); t.sz = frange(-1, 1);
        t.big = t.kind == K_ROCK && (legIndex > 0 || playTime > 20) && frand() < 0.3f;
        t.hp = t.kind == K_CRATE ? 1 : (t.big ? 3 : 1);
        t.variant = t.kind == K_CRATE ? (frand() < 0.3f ? ITEM_BOMB : (frand() < 0.57f ? ITEM_ARMOR : ITEM_POWER)) : (int)(frand() * 3) % 3;
        t.flash = 0;
        return;
    }
}

static int enemyCount() { int n = 0; for (int i = 0; i < MAX_ENEMIES; i++) n += enemies[i].on; return n; }

static void spawnEnemy(float x, float y, float z) {
    for (int k = 0; k < MAX_ENEMIES; k++) {
        if (enemies[k].on) continue;
        Enemy& e = enemies[k];
        e.on = true; e.state = 0;
        e.hp = 2 + legIndex * 0.25f + (playTime > 90 ? 1 : 0);
        e.baseX = frange(-4.5f, 4.5f); e.baseY = frange(0.2f, 3.2f);
        e.x = x; e.y = y; e.z = z;
        e.targetZ = frange(22, 32);
        e.phase = frange(0, TAU);
        e.fireT = frange(1.0f, 1.8f);
        e.flash = 0; e.vx = 0;
        return;
    }
}

static void spawnTurret() {
    for (int k = 0; k < MAX_TURRETS; k++) {
        if (turrets[k].on) continue;
        Turret& u = turrets[k];
        u.on = true; u.side = frand() < 0.5f ? -1 : 1;
        u.y = frange(-3.5f, 5.0f); u.z = SPAWN_Z;
        u.hp = 2 + legIndex * 0.2f; u.fireT = frange(0.6f, 1.8f); u.flash = 0;
        return;
    }
}

static void spawnBoss() {
    boss.on = true; boss.state = 0; boss.pattern = 0; boss.burst = 0;
    boss.x = 0; boss.y = 2; boss.z = SPAWN_Z + 25;
    boss.maxHp = boss.hp = 40 + 15 * legIndex;
    boss.t = 0; boss.attackT = 2.5f; boss.flash = 0; boss.dieT = 0; boss.dieFx = 0;
    bossSpawned = true;
    event(EV_BOSS_IN);
    banner("WARNING", "MEGA SHIP INBOUND", rgb(255, 80, 90), 3);
    sfxBossAlert();
}

// -------------------------------------------------------------- scoring ----
static void addKill(int pts) {
    score += pts; kills++;
    if (!firstKill) { firstKill = true; event(EV_FIRST_KILL); }
}

static void arrive() {
    farthest = legIndex;
    event(EV_WAYPOINT, legIndex);
    banner("ARRIVED", wp(legIndex).name, rgb(120, 255, 200), 3);
    sfxWaypoint();
    if (combatMode) score += 100 + 25 * legIndex;
    legIndex++;
    legStart = travel;
    bossSpawned = false;
}

static void gameOver() {
    mode = OVER; modeTimer = 0;
    sfxGameOver();
    burst(v3(plX, plY, 0), 90, rgb(255, 170, 60), 14);
    burst(v3(plX, plY, 0), 40, rgb(210, 220, 255), 10);
    shake = 0.6f;
    if (score > best) { best = score; newBest = true; }
    autopilot = 0;
    event(EV_GAME_OVER);
}

static void hurtPlayer(float dmg) {
    if (!combatMode || mode != PLAY || invuln > 0 || powerT > 0 || rollOn) return;
    armor -= dmg * diffDamage(); combo = 0;
    shake = 0.4f; flash = 0.3f; invuln = 0.7f;
    sfxHurt();
    burst(v3(plX, plY, 0), 25, rgb(255, 140, 60), 9);
    event(EV_HIT, (int)dmg);
    if (armor < maxArmor * 0.3f && !lowWarned) { lowWarned = true; event(EV_ARMOR_LOW); }
    if (armor <= 0) { armor = 0; gameOver(); }
}

static void giveItem(int k) {
    if (items[k] < 9) items[k]++;
    char buf[24]; copyText(buf, "+", 24);
    int n = 1; for (const char* p = ITEM_NAME[k]; *p && n < 23; p++) buf[n++] = *p; buf[n] = 0;
    message(buf, k == 0 ? rgb(255, 120, 100) : (k == 1 ? rgb(130, 235, 160) : rgb(255, 225, 120)));
    sfxItemGet();
    event(EV_ITEM_GET, k);
}

static void destroyThing(Thing& t) {
    t.on = false;
    V3 p = v3(t.x, t.y, t.z);
    if (t.kind == K_CRATE) {
        burst(p, 24, rgb(255, 230, 150), 8);
        giveItem(t.variant);
        return;
    }
    addKill(t.big ? 5 : 2);
    sfxBoom(t.big);
    burst(p, t.big ? 60 : 32, rgb(255, 140, 60), t.big ? 13 : 9);
    burst(p, t.big ? 24 : 12, rgb(170, 115, 90), 6);
    if (t.big && shake < 0.15f) shake = 0.15f;
}

static void hitThing(Thing& t, float dmg) {
    t.hp -= dmg; t.flash = 0.07f;
    if (t.hp <= 0) destroyThing(t); else sfxRockHit();
}

static void hitEnemy(Enemy& e, float dmg) {
    e.hp -= dmg; e.flash = 0.08f;
    if (e.hp > 0) { sfxEnemyHit(); return; }
    e.on = false;
    addKill(10);
    sfxBoom(true);
    burst(v3(e.x, e.y, e.z), 70, rgb(255, 90, 170), 14);
    burst(v3(e.x, e.y, e.z), 40, rgb(255, 200, 90), 10);
    if (shake < 0.2f) shake = 0.2f;
    event(EV_ENEMY_DOWN);
}

static void hitTurret(Turret& u, float dmg) {
    u.hp -= dmg; u.flash = 0.08f;
    if (u.hp > 0) { sfxEnemyHit(); return; }
    u.on = false;
    addKill(15);
    sfxBoom(false);
    burst(v3(u.side * WALL_X * 0.95f, u.y, u.z), 40, rgb(255, 150, 60), 10);
    event(EV_TURRET_DOWN);
}

static void hitBoss(float dmg) {
    if (!boss.on || boss.dieT > 0 || boss.state == 0) return;
    boss.hp -= dmg; boss.flash = 0.06f;
    if (boss.hp > 0) { sfxEnemyHit(); return; }
    boss.hp = 0; boss.dieT = 1.8f;
    addKill(150 + 50 * legIndex);
    sfxBoom(true);
    shake = 0.7f;
    event(EV_BOSS_DOWN);
    for (int i = 0; i < MAX_SHOTS; i++) shots[i].on = false;
}

// Does a point lie on the boss's hull? (core plus the wide wings)
static bool onBoss(float x, float y, float z, float pad) {
    float dx = fabs_(x - boss.x), dy = fabs_(y - boss.y), dz = fabs_(z - boss.z);
    if (dz > 7 + pad) return false;
    return (dx < 5.6f + pad && dy < 4.0f + pad) || (dx < 16.0f + pad && dy < 2.8f + pad);
}

// The heavy cannon's shells burst, damaging everything nearby.
static void splash(V3 p, float r, float dmg) {
    burst(p, 30, rgb(255, 180, 60), 10);
    for (int i = 0; i < MAX_THINGS; i++) {
        Thing& t = things[i];
        if (t.on && (t.kind == K_ROCK || t.kind == K_CRATE) && near3_(t.x - p.x, t.y - p.y, t.z - p.z, r)) hitThing(t, dmg);
    }
    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy& e = enemies[i];
        if (e.on && near3_(e.x - p.x, e.y - p.y, e.z - p.z, r + 1)) hitEnemy(e, dmg);
    }
    for (int i = 0; i < MAX_TURRETS; i++) {
        Turret& u = turrets[i];
        if (u.on && near3_(u.side * WALL_X - p.x, u.y - p.y, u.z - p.z, r + 1)) hitTurret(u, dmg);
    }
}

// ------------------------------------------------------ items & moves ----
static void useItem(int k) {
    if (mode != PLAY) return;
    if (items[k] <= 0) { event(EV_NO_ITEM, k); return; }
    if (k == ITEM_ARMOR && armor >= maxArmor) { message("ARMOR ALREADY FULL", rgb(130, 235, 160)); return; }
    items[k]--;
    sfxUseItem();
    event(EV_ITEM_USE, k);
    if (k == ITEM_BOMB) {   // clears the field and hurts the mega ship
        sfxBomb();
        bombFlash = 0.6f; shake = 0.5f;
        for (int i = 0; i < MAX_THINGS; i++) if (things[i].on && things[i].kind == K_ROCK && things[i].z < 130) destroyThing(things[i]);
        for (int i = 0; i < MAX_ENEMIES; i++) if (enemies[i].on && enemies[i].z < 130) hitEnemy(enemies[i], 99);
        for (int i = 0; i < MAX_TURRETS; i++) if (turrets[i].on && turrets[i].z < 130) hitTurret(turrets[i], 99);
        for (int i = 0; i < MAX_SHOTS; i++) shots[i].on = false;
        hitBoss(12 + legIndex * 2.0f);
        banner("BOMB", "FIELD CLEARED", rgb(255, 140, 100), 1.6f);
    } else if (k == ITEM_ARMOR) {
        armor = fmin_(maxArmor, armor + maxArmor * 0.4f);
        if (armor >= maxArmor * 0.5f) lowWarned = false;
        burst(v3(plX, plY, 0), 30, rgb(130, 235, 160), 6);
        message("ARMOR +40%", rgb(130, 235, 160));
    } else {
        powerT = 6;
        sfxPowerUp();
        banner("POWER-UP", "INVINCIBLE + WARP BOOST", rgb(255, 225, 120), 2);
    }
}

static void startRoll(int dir) {
    if (mode != PLAY || rollOn || rollCD > 0) return;
    rollOn = true; rollT = 0; rollDir = dir < 0 ? -1 : 1; rollCD = ROLL_CD;
    sfxRoll();
    event(EV_ROLL, rollDir);
}

static void setWeapon(int w) {
    w = ((w % 4) + 4) % 4;
    if (w == weapon) return;
    weapon = w;
    sfxSwitch();
    event(EV_WEAPON, w);
}

static void fireWeapon() {
    const Weapon& w = WEAPONS[weapon];
    int sides[2] = { -1, 1 }, n = 2;
    if (weapon == 0) { sides[0] = gunSide; n = 1; gunSide = -gunSide; }   // vulcan alternates guns
    if (weapon == 3) { sides[0] = 0; n = 1; }                              // cannon fires from the nose
    for (int k = 0; k < n; k++)
        for (int i = 0; i < MAX_LASERS; i++) if (!lasers[i].on) {
            lasers[i].on = true; lasers[i].w = weapon;
            lasers[i].x = plX + sides[k] * 1.25f; lasers[i].y = plY - 0.05f; lasers[i].z = 0.8f;
            if (sides[k] < 0) muzzleL = 0.05f; else if (sides[k] > 0) muzzleR = 0.05f; else muzzleL = muzzleR = 0.05f;
            break;
        }
    if (powerT <= 0) heat += w.heat;
    if (heat >= 100) {
        heat = 100; overheated = true;
        sfxOverheat(); message("OVERHEAT // COOLING", rgb(255, 120, 60));
        event(EV_OVERHEAT);
    }
    fireCooldown = w.cd * (powerT > 0 ? 0.7f : 1);
    sfxWeapon(weapon);
}

// ------------------------------------------------------------ autopilot ----
// A.L.I.C.E. flies: dodges incoming fire, picks targets, aims, shoots, swaps weapons and spends supplies.
static int autopilotInput(float dt) {
    int in = 0;
    apItemCD -= dt; apWeaponCD -= dt;
    float S = worldSpeed();

    // 1) anything about to hit us?
    float dangerT = 99, ddx = 0, ddy = 0; bool shotDanger = false;
    for (int i = 0; i < MAX_SHOTS; i++) {
        const Shot& q = shots[i];
        if (!q.on || q.vz >= 0 || q.z < 0) continue;
        float t = q.z / -q.vz;
        if (t > 1.2f) continue;
        float px = q.x + q.vx * t, py = q.y + q.vy * t;
        if (fabs_(px - plX) < 2.0f && fabs_(py - plY) < 2.0f && t < dangerT) { dangerT = t; ddx = plX - px; ddy = plY - py; shotDanger = true; }
    }
    for (int i = 0; i < MAX_THINGS; i++) {
        const Thing& t = things[i];
        if (!t.on || t.kind != K_ROCK || t.z < 0) continue;
        float r = t.big ? 2.6f : 1.5f, tt = t.z / (S + t.extra);
        if (tt < 0.55f && fabs_(t.x - plX) < r + 1.3f && fabs_(t.y - plY) < r + 1.3f && tt < dangerT) { dangerT = tt; ddx = plX - t.x; ddy = plY - t.y; shotDanger = false; }
    }
    for (int i = 0; i < MAX_ENEMIES; i++) {
        const Enemy& e = enemies[i];
        if (!e.on || e.state != 2 || e.z < 0) continue;
        float tt = e.z / (60 + S);
        if (tt < 0.8f && fabs_(e.x - plX) < 3.5f && fabs_(e.y - plY) < 3 && tt < dangerT) { dangerT = tt; ddx = plX - e.x; ddy = plY - e.y; shotDanger = false; }
    }
    if (dangerT < 1.2f) {
        apKind = 7; apRange = dangerT * S;
        if (shotDanger && dangerT < 0.35f && rollCD <= 0) startRoll(ddx >= 0 ? 1 : -1);
        bool canRight = plX < MAX_X - 1, canLeft = plX > -MAX_X + 1;
        if ((ddx >= 0 && canRight) || !canLeft) in |= IN_RIGHT; else in |= IN_LEFT;
        if (fabs_(ddy) > 0.3f) in |= (ddy > 0 && plY < MAX_Y - 0.5f) ? IN_UP : IN_DOWN;
        return in;
    }

    // 2) choose a target: hostiles first, then supplies and rocks, then stars to catch
    int kind = 0; float tx = plX, ty = plY, tz = 999, tol = 1.0f; int hostiles = 0;
    if (boss.on && boss.state == 1 && boss.dieT <= 0) { kind = 4; tx = boss.x; ty = boss.y - 0.2f; tz = boss.z; tol = 3.5f; }
    for (int i = 0; i < MAX_ENEMIES; i++) {
        const Enemy& e = enemies[i];
        if (!e.on || e.z < 6 || e.z > 110) continue;
        hostiles++;
        if (kind != 4 && e.z < tz) { kind = 2; tx = e.x; ty = e.y; tz = e.z; tol = 1.8f; }
    }
    for (int i = 0; i < MAX_TURRETS; i++) {
        const Turret& u = turrets[i];
        if (!u.on || u.z < 6 || u.z > 100) continue;
        hostiles++;
        if (kind != 4 && kind != 2 && u.z < tz) { kind = 3; tx = u.side * (WALL_X - 1.25f); ty = u.y; tz = u.z; tol = 0.5f; }
    }
    if (!kind) {
        for (int i = 0; i < MAX_THINGS; i++) {
            const Thing& t = things[i];
            if (!t.on || t.z < 8 || t.z > 95) continue;
            if (t.kind == K_ROCK || t.kind == K_CRATE) {
                if (t.kind == K_ROCK) hostiles++;
                float r = t.kind == K_CRATE ? 1.0f : (t.big ? 2.6f : 1.5f);
                if (t.z < tz) { kind = t.kind == K_CRATE ? 6 : 1; tx = t.x; ty = t.y; tz = t.z; tol = fmax_(0.3f, r + 0.4f - 1.25f); if (t.kind == K_CRATE) tol = 0.15f; }
            }
        }
    }
    if (!kind) {
        for (int i = 0; i < MAX_THINGS; i++) {
            const Thing& t = things[i];
            if (!t.on || t.z < 3 || t.z > 80) continue;
            bool want = t.kind == K_STAR || (t.kind == K_HEART && armor < maxArmor * 0.8f);
            if (want && t.z < tz) { kind = 5; tx = t.x; ty = t.y; tz = t.z; tol = 0.6f; }
        }
    }
    apKind = kind; apRange = kind ? tz : 0;
    if (kind == 6) tx += (plX < tx ? -1.25f : 1.25f);   // line one gun up with the crate
    if (kind == 1 && fabs_(tx - plX) > 1.25f) tx += (plX < tx ? -1.25f : 1.25f);
    if (kind) {
        float dx = tx - plX, dy = ty - plY;
        if (dx > 0.3f) in |= IN_RIGHT; else if (dx < -0.3f) in |= IN_LEFT;
        if (dy > 0.3f) in |= IN_UP; else if (dy < -0.3f) in |= IN_DOWN;
        if (heat > 86) apCooling = true;
        if (heat < 35) apCooling = false;
        bool shootable = kind != 5;
        if (shootable && !apCooling && fabs_(dx) < tol + 0.6f && fabs_(dy) < tol + 0.6f) in |= IN_FIRE;
        // weapon choice
        int want = kind == 4 ? 2 : (kind == 2 || kind == 3) ? 1 : 0;
        if (kind == 1) { for (int i = 0; i < MAX_THINGS; i++) if (things[i].on && things[i].kind == K_ROCK && things[i].big && fabs_(things[i].z - tz) < 1) want = 2; }
        if (want != weapon && apWeaponCD <= 0) { setWeapon(want); apWeaponCD = 4.0f; }
    }
    // 3) supplies
    if (apItemCD <= 0) {
        if (armor < maxArmor * 0.45f && items[ITEM_ARMOR] > 0) { useItem(ITEM_ARMOR); apItemCD = 3; }
        else if (items[ITEM_BOMB] > 0 && ((boss.on && boss.state == 1 && boss.hp > boss.maxHp * 0.4f) || hostiles >= 5)) { useItem(ITEM_BOMB); apItemCD = 4; }
        else if (items[ITEM_POWER] > 0 && powerT <= 0 && ((boss.on && boss.state == 1) || armor < maxArmor * 0.3f)) { useItem(ITEM_POWER); apItemCD = 7; }
    }
    return in;
}

// ---------------------------------------------------------- main update ----
static void updatePlay(float dt, int input) {
    playTime += dt;
    float S = worldSpeed();
    travel += S * dt;
    if (powerT > 0) { powerT -= dt; if (powerT <= 0) event(EV_POWER_END); }
    if (invuln > 0) invuln -= dt;
    if (rollCD > 0) rollCD -= dt;
    if (autopilot) input = autopilotInput(dt);

    // --- engines: ease toward the throttle setting; the afterburner burns fuel that recharges
    throttleNow += (throttleSet - throttleNow) * fmin_(1, dt * 1.8f);
    bool wantBoost = (input & IN_BOOST) && throttleNow > 0.05f;
    if (wantBoost && boostFuel > 0.02f) {
        if (!boosting) sfxBoost();
        boosting = true; boostFuel = fmax_(0, boostFuel - dt / 3.0f); boostDelay = 0.8f;
    } else {
        boosting = false;
        if (boostDelay > 0) boostDelay -= dt; else boostFuel = fmin_(1, boostFuel + dt / 7.0f);
    }

    // --- flying: left/right and up/down, banking into turns
    float tvx, tvy, sp = shipSpeed();
    if (touchOn && !autopilot) {
        tvx = clampf((touchX - plX) * 7, -sp * 1.25f, sp * 1.25f);
        tvy = clampf((touchY - plY) * 7, -sp * 0.85f, sp * 0.85f);
    } else if (padOn && !autopilot && (padX != 0 || padY != 0)) {   // analog stick: speed follows how far it is pushed
        tvx = padX * sp;
        tvy = padY * sp * 0.7f * (optInvertY > 0 ? -1 : 1);
    } else {
        tvx = ((input & IN_RIGHT) ? sp : 0) - ((input & IN_LEFT) ? sp : 0);
        tvy = (((input & IN_UP) ? sp * 0.7f : 0) - ((input & IN_DOWN) ? sp * 0.7f : 0)) * (optInvertY > 0 ? -1 : 1);
    }
    float k = fmin_(1, dt * 10);
    plVX += (tvx - plVX) * k; plVY += (tvy - plVY) * k;
    plX += plVX * dt;
    if (rollOn) {   // barrel roll: a quick sideways dash with a deflector shield
        rollT += dt;
        float p = rollT / ROLL_DUR;
        if (p >= 1) rollOn = false;
        else plX += rollDir * ROLL_DASH * PI / (2 * ROLL_DUR) * fsin(PI * p) * dt;
    }
    plX = clampf(plX, -MAX_X, MAX_X);
    plY = clampf(plY + plVY * dt, MIN_Y, MAX_Y);
    plRoll += (-plVX * 0.045f - plRoll) * k;
    plPitch += (-plVY * 0.04f - plPitch) * k;

    // --- weapons and heat
    heat = fmax_(0, heat - 38 * dt);
    if (overheated && heat < 35) overheated = false;
    fireCooldown -= dt;
    bool firing = (input & IN_FIRE) || (touchOn && !autopilot && optTouchFire > 0);
    if (firing && fireCooldown <= 0 && !overheated) fireWeapon();

    // --- the journey: trench run mid-leg, mega ship at the end
    float prog = legProgress();
    bool trenchNow = travel >= trenchA() && travel <= trenchB();
    if (trenchNow != inTrench) {
        inTrench = trenchNow;
        event(inTrench ? EV_TRENCH_IN : EV_TRENCH_OUT);
        if (inTrench) { banner("TRENCH RUN", combatMode ? "WATCH THE WALL TURRETS" : "THREAD THE CANYON", rgb(255, 170, 60)); sfxTrench(); flash = 0.15f; }
    }
    if (prog >= 1 && !boss.on) {
        if (combatMode && !bossSpawned) spawnBoss();
        else if (!combatMode) arrive();
    }
    if (boss.on && boss.dieT <= 0) travel = fmin_(travel, legStart + LEG_LEN);   // the mega ship blocks the way

    // --- spawning
    spawnTimer -= dt;
    if (spawnTimer <= 0) {
        spawnThing();
        float gap = fmax_(0.62f - legIndex * 0.02f - playTime * 0.002f, 0.24f);
        if (inTrench || boss.on) gap *= 1.8f;
        if (throttleNow < 0.05f) gap *= 4;
        spawnTimer = gap * frange(0.7f, 1.3f);
    }
    bool trenchAhead = travel + SPAWN_Z >= trenchA() && travel + SPAWN_Z <= trenchB();
    if (combatMode && trenchAhead) {
        turretTimer -= dt * (throttleNow < 0.05f ? 0.2f : 1);
        if (turretTimer <= 0) { spawnTurret(); turretTimer = fmax_(1.6f - legIndex * 0.06f, 0.8f) * frange(0.7f, 1.2f); }
    }
    if (combatMode && !inTrench && !trenchAhead && !boss.on && playTime > 6) {
        enemyTimer -= dt;
        int allowed = 1 + legIndex / 3 + (int)(playTime / 60); if (allowed > 4) allowed = 4;
        if (enemyTimer <= 0 && enemyCount() < allowed) {
            spawnEnemy(frange(-4.5f, 4.5f), 8, SPAWN_Z + 10);
            enemyTimer = fmax_(6 - legIndex * 0.3f - playTime * 0.02f, 2.5f) * frange(0.8f, 1.2f);
        }
    }

    // --- stars, rocks, crates, hearts
    for (int i = 0; i < MAX_THINGS; i++) {
        Thing& t = things[i];
        if (!t.on) continue;
        t.z -= (S + t.extra) * dt;
        t.x += t.vx * dt; t.y += t.vy * dt;
        t.ax += t.sx * dt; t.ay += t.sy * dt * (t.kind == K_STAR ? 2.0f : 1.0f); t.az += t.sz * dt;
        if (t.flash > 0) t.flash -= dt;
        float r = t.kind == K_ROCK ? (t.big ? 2.6f : 1.5f) : 1.0f;
        float pick = t.kind == K_ROCK ? r + PLAYER_R * 0.8f : r + 1.2f;
        if (near3_(t.x - plX, t.y - plY, t.z, pick)) {
            V3 p = v3(t.x, t.y, t.z);
            if (t.kind == K_STAR) {
                t.on = false; combo++; score += multiplier(); sfxStar(combo);
                burst(p, 18, rgb(255, 220, 90), 7);
                if (combo == 10 || combo == 25 || combo == 50) event(EV_COMBO, combo);
            } else if (t.kind == K_HEART) {
                t.on = false; armor = fmin_(maxArmor, armor + 25); sfxHeart();
                if (armor >= maxArmor * 0.5f) lowWarned = false;
                burst(p, 22, rgb(255, 110, 140), 7); message("REPAIR +25", rgb(255, 150, 170));
            } else if (t.kind == K_CRATE) {
                t.on = false; burst(p, 20, rgb(255, 230, 150), 6); giveItem(t.variant);   // flying into a crate also collects it
            } else if (invuln <= 0 && !rollOn && powerT <= 0 && combatMode) {
                t.on = false;
                burst(p, 30, rgb(255, 130, 60), 10); sfxBoom(false);
                hurtPlayer(t.big ? 34 : 22);
            }
        } else if (t.z < camZ + 2) {
            if (t.kind == K_STAR) combo = 0;
            t.on = false;
        }
    }

    // --- enemy fighters
    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy& e = enemies[i];
        if (!e.on) continue;
        if (e.flash > 0) e.flash -= dt;
        float ox = e.x;
        if (e.state == 0) {
            e.z += (e.targetZ - e.z) * fmin_(1, dt * 1.6f);
            e.y += (e.baseY - e.y) * fmin_(1, dt * 2);
            e.x += (e.baseX - e.x) * fmin_(1, dt * 2);
            if (e.z - e.targetZ < 3) { e.state = 1; e.stateT = frange(6, 9); sfxWarn(); event(EV_ENEMY_ARRIVE); }
        } else if (e.state == 1) {
            e.phase += dt * 1.2f;
            e.x = e.baseX + fsin(e.phase) * 4.0f;
            e.y = e.baseY + fsin(e.phase * 1.7f) * 1.2f;
            e.fireT -= dt;
            if (e.fireT <= 0) {
                V3 from = v3(e.x, e.y - 0.1f, e.z - 3.2f);
                fireShot(from, fmin_(24 + playTime * 0.08f + legIndex, 40), 14, 0);
                burst(from, 5, rgb(255, 80, 120), 3);
                sfxEnemyShot();
                e.fireT = fmax_(2.2f - legIndex * 0.06f - playTime * 0.004f, 1.0f) * frange(0.8f, 1.25f) * diffFire();
            }
            e.stateT -= dt;
            if (e.stateT <= 0) { e.state = 2; sfxDive(); event(EV_ENEMY_DIVE); }
        } else {
            e.z -= (60 + S) * dt;
            e.x += (plX - e.x) * dt * 0.5f;
            e.y += (plY - e.y) * dt * 0.5f;
            if (e.z < camZ) e.on = false;
        }
        e.vx = dt > 0 ? (e.x - ox) / dt : 0;
        if (e.on && near3_(e.x - plX, e.y - plY, e.z, 2.3f + PLAYER_R) && invuln <= 0 && !rollOn && powerT <= 0 && combatMode) {
            e.on = false;
            burst(v3(e.x, e.y, e.z), 50, rgb(255, 90, 160), 12);
            sfxBoom(true);
            hurtPlayer(30);
        }
    }

    // --- wall turrets
    for (int i = 0; i < MAX_TURRETS; i++) {
        Turret& u = turrets[i];
        if (!u.on) continue;
        u.z -= S * dt;
        if (u.flash > 0) u.flash -= dt;
        if (u.z < camZ + 2) { u.on = false; continue; }
        if (u.z < 95 && u.z > 8) {
            u.fireT -= dt;
            if (u.fireT <= 0) {
                fireShot(v3(u.side * (WALL_X - 1.6f), u.y + 0.1f, u.z - 1.6f), 24 + legIndex, 12, 1);
                sfxTurretShot();
                u.fireT = fmax_(2.4f - legIndex * 0.07f, 1.1f) * frange(0.8f, 1.2f) * diffFire();
            }
        }
    }

    // --- the mega ship
    if (boss.on) {
        if (boss.flash > 0) boss.flash -= dt;
        if (boss.dieT > 0) {   // a chain of explosions, then the way is clear
            boss.dieT -= dt; boss.dieFx -= dt;
            boss.y -= dt * 1.2f;
            if (boss.dieFx <= 0) {
                boss.dieFx = 0.12f;
                V3 p = v3(boss.x + frange(-10, 10), boss.y + frange(-1.5f, 2), boss.z + frange(-4, 4));
                burst(p, 30, frand() < 0.5f ? rgb(255, 150, 60) : rgb(255, 230, 150), 12);
                sfxBoom(frand() < 0.4f);
                if (shake < 0.2f) shake = 0.2f;
            }
            if (boss.dieT <= 0) {
                boss.on = false;
                burst(v3(boss.x, boss.y, boss.z), 160, rgb(255, 200, 90), 22);
                sfxBoom(true); shake = 0.8f; bombFlash = 0.4f;
                arrive();
            }
        } else if (boss.state == 0) {
            boss.z += (46 - boss.z) * fmin_(1, dt * 0.9f);
            if (boss.z < 50) boss.state = 1;
        } else {
            boss.t += dt;
            boss.x = fsin(boss.t * 0.45f) * 5;
            boss.y = 1.6f + fsin(boss.t * 0.8f) * 1.1f;
            V3 gunL = v3(boss.x - 2.9f, boss.y - 3.2f, boss.z - 6), gunR = v3(boss.x + 2.9f, boss.y - 3.2f, boss.z - 6);
            float sp = 26 + legIndex;
            if (boss.burst > 0) {
                boss.burstT -= dt;
                if (boss.burstT <= 0) { fireShot(boss.burst & 1 ? gunL : gunR, sp + 6, 18, 2); sfxBossShot(); boss.burst--; boss.burstT = 0.18f; }
            }
            boss.attackT -= dt;
            if (boss.attackT <= 0) {
                if (boss.pattern == 0) {          // fan of five
                    for (int s = -2; s <= 2; s++) fireShot(s < 0 ? gunL : gunR, sp, 18, 2, s * 2.2f);
                    sfxBossShot();
                } else if (boss.pattern == 1) {   // rapid aimed burst
                    boss.burst = 4; boss.burstT = 0;
                } else {                          // launch fighters
                    if (enemyCount() < 2) { spawnEnemy(boss.x - 3, boss.y, boss.z - 3); spawnEnemy(boss.x + 3, boss.y, boss.z - 3); }
                    else { for (int s = -1; s <= 1; s++) fireShot(gunL, sp, 18, 2, s * 3.0f); sfxBossShot(); }
                }
                boss.pattern = (boss.pattern + 1) % 3;
                boss.attackT = fmax_(2.2f - legIndex * 0.06f, 1.2f) * diffFire();
            }
        }
    }

    // --- enemy fire (a barrel roll deflects it)
    for (int i = 0; i < MAX_SHOTS; i++) {
        Shot& q = shots[i];
        if (!q.on) continue;
        q.x += q.vx * dt; q.y += q.vy * dt; q.z += q.vz * dt - (q.kind == 1 ? 0 : 0);
        if (q.z < camZ || q.z > 220) { q.on = false; continue; }
        if (rollOn && near3_(q.x - plX, q.y - plY, q.z, 3.0f)) {
            q.on = false; score += 10;
            burst(v3(q.x, q.y, q.z), 12, rgb(140, 240, 255), 6);
            sfxDeflect(); message("BOLT DEFLECTED +10", rgb(140, 240, 255));
            event(EV_DEFLECT);
        } else if (near3_(q.x - plX, q.y - plY, q.z, 0.55f + PLAYER_R) && invuln <= 0) {
            q.on = false;
            burst(v3(q.x, q.y, q.z), 14, rgb(255, 80, 120), 6);
            hurtPlayer(q.dmg);
        }
    }

    // --- your lasers
    float dm = dmgMul();
    for (int i = 0; i < MAX_LASERS; i++) {
        Laser& L = lasers[i];
        if (!L.on) continue;
        L.z += WEAPONS[L.w].speed * dt;
        if (L.z > SPAWN_Z + 25) { L.on = false; continue; }
        float dmg = WEAPONS[L.w].dmg * dm;
        bool hit = false;
        for (int j = 0; j < MAX_THINGS && !hit; j++) {
            Thing& t = things[j];
            if (!t.on || (t.kind != K_ROCK && t.kind != K_CRATE)) continue;   // lasers pass through stars and hearts
            float r = t.kind == K_CRATE ? 1.0f : (t.big ? 2.6f : 1.5f);
            if (fabs_(L.x - t.x) < r + 0.45f && fabs_(L.y - t.y) < r + 0.45f && fabs_(L.z - t.z) < r + 1.5f) {
                hit = true; burst(v3(L.x, L.y, t.z - r), 5, rgb(140, 240, 255), 4); hitThing(t, dmg);
            }
        }
        for (int j = 0; j < MAX_ENEMIES && !hit; j++) {
            Enemy& e = enemies[j];
            if (e.on && fabs_(L.x - e.x) < 2.6f && fabs_(L.y - e.y) < 2.6f && fabs_(L.z - e.z) < 3.4f) {
                hit = true; burst(v3(L.x, L.y, e.z - 1.5f), 6, rgb(140, 240, 255), 5); hitEnemy(e, dmg);
            }
        }
        for (int j = 0; j < MAX_TURRETS && !hit; j++) {
            Turret& u = turrets[j];
            if (u.on && fabs_(L.x - u.side * (WALL_X - 0.6f)) < 1.6f && fabs_(L.y - u.y) < 1.4f && fabs_(L.z - u.z) < 2.2f) {
                hit = true; burst(v3(L.x, L.y, u.z - 1), 6, rgb(140, 240, 255), 5); hitTurret(u, dmg);
            }
        }
        if (!hit && boss.on && boss.state == 1 && boss.dieT <= 0 && onBoss(L.x, L.y, L.z, 0.3f)) {
            hit = true; burst(v3(L.x, L.y, L.z), 6, rgb(140, 240, 255), 5); hitBoss(dmg);
        }
        if (hit) {
            if (L.w == 3) splash(v3(L.x, L.y, L.z), 4.5f, dmg * 0.6f);
            L.on = false;
        }
    }
}

// =============================================================== drawing ====
static int horizonRow = 0;
static void buildSky() {
    horizonRow = (int)(H / 2 - F * sinP / cosP);
    for (int y = 0; y < H; y++) {
        float t = clampf((float)y / horizonRow, 0, 1);
        u32 c = mix(rgb(4, 4, 20), FOG, t * t * t);
        for (int x = 0; x < W; x++) skybuf[y * W + x] = c;
    }
    for (int k = 0; k < 160; k++) {
        int x = (int)frange(0, W), y = (int)frange(0, horizonRow - 4);
        float b = frange(0.3f, 1) * (1 - (float)y / horizonRow);
        skybuf[y * W + x] = mix(skybuf[y * W + x], rgb(230, 230, 255), b);
    }
}

// The body you are flying toward. It grows as you get closer.
static void drawDestination(int shakeX, int shakeY) {
    if (mode == TITLE) return;   // the hangar has the ship cards there
    const Waypoint& w = wp(legIndex);
    float prog = mode == TITLE ? 0.5f : legProgress();
    float r = (10 + 34 * prog * prog) * w.size + 4;
    float cx = W * 0.72f + shakeX, cy = horizonRow * 0.55f + shakeY;
    int lim = horizonRow + shakeY;
    if (w.star) {   // a glowing sun with a corona
        float R = r * 2.4f;
        for (int y = (int)(cy - R); y < (int)(cy + R) && y < lim; y++) for (int x = (int)(cx - R); x < (int)(cx + R); x++) {
            if ((unsigned)x >= (unsigned)W || (unsigned)y >= (unsigned)H) continue;
            float dx = (x + 0.5f - cx) / r, dy = (y + 0.5f - cy) / r, d = dx * dx + dy * dy;
            if (d < 1) fb[y * W + x] = mix(w.c2, rgb(255, 255, 255), 1 - d);
            else { float a = 1 / (d * d) * 0.9f; addPx(x, y, w.c1, a); }
        }
        return;
    }
    V3 L = norm(v3(-0.6f, -0.5f, 0.65f));
    for (int y = (int)(cy - r * 2.1f); y < (int)(cy + r * 2.1f) && y < lim; y++) for (int x = (int)(cx - r * 2.1f); x < (int)(cx + r * 2.1f); x++) {
        if ((unsigned)x >= (unsigned)W || (unsigned)y >= (unsigned)H) continue;
        float dx = (x + 0.5f - cx) / r, dy = (y + 0.5f - cy) / r;
        float d = dx * dx + dy * dy;
        u32& o = fb[y * W + x];
        if (d < 1) {
            float nz = fsqrt(1 - d);
            float l = 0.12f + 0.88f * fmax_(0, dx * L.x + dy * L.y + nz * L.z);
            float band = 0.5f + 0.5f * fsin(dy * 9 + dx * 1.5f);
            u32 base = mix(w.c1, w.c2, band * 0.7f);
            o = rgb((int)(R_(base) * l), (int)(G_(base) * l), (int)(B_(base) * l));
        }
        if (w.rings) {
            float rx = dx / 2.0f, ry = (dy - dx * 0.18f) / 0.42f;
            float rd = rx * rx + ry * ry;
            if (rd > 0.62f && rd < 1.0f && !(d < 1 && ry < 0))
                o = mix(o, mix(w.c2, rgb(230, 220, 240), 0.5f), 0.65f * (1 - fabs_(rd - 0.81f) / 0.19f));
        }
    }
}

static void drawWorldBackground(int shakeY) {
    for (int y = 0; y < H; y++) {
        u32* row = fb + y * W;
        float b = -((y + 0.5f) - cys) / F;
        float dy = b * cosP - sinP;
        if (dy > -0.003f) {
            int sr = y - shakeY; if (sr < 0) sr = 0; if (sr >= H) sr = H - 1;
            const u32* src = skybuf + sr * W;
            for (int x = 0; x < W; x++) row[x] = src[x];
            continue;
        }
        float t = (FLOOR_Y - camY) / dy;
        float dz = b * sinP + cosP;
        float wz = camZ + t * dz;
        float b2 = -((y + 1.5f) - cys) / F;
        float dy2 = b2 * cosP - sinP;
        float wz2 = camZ + ((FLOOR_Y - camY) / dy2) * (b2 * sinP + cosP);
        float zstep = fabs_(wz - wz2);
        float fog = clampf((t - FOG_NEAR * 0.6f) / (FOG_FAR - FOG_NEAR * 0.6f), 0, 1);
        float gzv = (wz + scrollZ) / 8;
        float gz = fabs_(gzv - ffloor(gzv + 0.5f)) * 8;
        float zint = clampf(1 - gz / (zstep * 1.1f + 0.04f), 0, 1);
        u32 ground = mix(rgb(22, 8, 44), FOG, fog);
        float xstep = t / F;
        float fadeGrid = 1 - fog;
        for (int x = 0; x < W; x++) {
            float wx = camX + t * ((x + 0.5f - cxs) / F);
            float gxv = wx / 4;
            float gx = fabs_(gxv - ffloor(gxv + 0.5f)) * 4;
            float xint = clampf(1 - gx / (xstep * 1.3f + 0.03f), 0, 1);
            u32 c = ground;
            if (zint > 0.01f) c = mix(c, rgb(255, 70, 205), zint * fadeGrid);
            if (xint > 0.01f) c = mix(c, rgb(140, 95, 255), xint * fadeGrid * 0.85f);
            row[x] = c;
        }
    }
}

static u32 litColour(u32 base, V3 n, float depth, float emissive) {
    float light = 0.34f + 0.8f * fmax_(0, dot(n, LIGHT)) + emissive;
    int r = (int)(R_(base) * light), g = (int)(G_(base) * light), b = (int)(B_(base) * light);
    return mix(rgb(r > 255 ? 255 : r, g > 255 ? 255 : g, b > 255 ? 255 : b), FOG, fogAt(depth));
}
static void quad(V3 a, V3 b, V3 c, V3 d, u32 col, V3 n, float emissive) {
    P2 pa = project(a), pb = project(b), pc = project(c), pd = project(d);
    if (!pa.ok || !pb.ok || !pc.ok || !pd.ok) return;
    float depth = 4.0f / (pa.iz + pb.iz + pc.iz + pd.iz);
    u32 lc = litColour(col, n, depth, emissive);
    tri(pa, pb, pc, lc); tri(pa, pc, pd, lc);
}

// The trench: steel walls and a ceiling, built from 8-unit panels that scroll with the world.
static void drawTrench() {
    float a = trenchA() - travel, b = trenchB() - travel;
    float z0 = fmax_(a, camZ + 2.5f), z1 = fmin_(b, SPAWN_Z + 20);
    if (z1 <= z0) return;
    float first = ffloor((travel + z0) / 8) * 8 - travel;
    for (float z = first; z < z1; z += 8) {
        float za = fmax_(z, z0), zb2 = fmin_(z + 8, z1);
        if (zb2 <= za) continue;
        int idx = (int)((travel + z) / 8 + 100000);
        u32 wall = (idx & 1) ? rgb(74, 84, 106) : rgb(88, 98, 122);
        for (int s = -1; s <= 1; s += 2) {
            float x = s * WALL_X;
            V3 n = v3(-s, 0, 0);
            quad(v3(x, FLOOR_Y, za), v3(x, CEIL_Y, za), v3(x, CEIL_Y, zb2), v3(x, FLOOR_Y, zb2), wall, n, 0);
            if (idx % 3 == 0) {   // glowing orange light strips
                float xi = x - s * 0.02f;
                quad(v3(xi, 1.9f, za), v3(xi, 2.3f, za), v3(xi, 2.3f, zb2 - 2), v3(xi, 1.9f, zb2 - 2), rgb(255, 160, 50), n, 0.9f);
            }
            if (idx % 2 == 0) {   // panel seams
                float xi = x - s * 0.02f;
                quad(v3(xi, FLOOR_Y, za), v3(xi, CEIL_Y, za), v3(xi, CEIL_Y, za + 0.3f), v3(xi, FLOOR_Y, za + 0.3f), rgb(40, 44, 58), n, 0);
            }
        }
        quad(v3(-WALL_X, CEIL_Y, za), v3(WALL_X, CEIL_Y, za), v3(WALL_X, CEIL_Y, zb2), v3(-WALL_X, CEIL_Y, zb2), (idx & 1) ? rgb(44, 48, 62) : rgb(52, 56, 72), v3(0, -1, 0), 0);
    }
}

static void drawShipAt(V3 pos, float yaw, float pitch, float roll, float scale, int type) {
    drawMesh(shipMesh[type], pos, scale, yaw, pitch, roll, 0, false);
    M3 R = rotation(yaw, pitch, roll);
    float f = 0.8f + 0.2f * fsin(clock * 40);
    for (int s = -1; s <= 1; s += 2) {
        V3 e = add(pos, apply(R, mul(v3(0.3f * s, 0, -1.3f), scale)));
        float burn = (mode == PLAY && boosting) ? 1.9f : 0.6f + 0.6f * throttleNow;
        glow(e, 0.55f * scale * f * burn, boosting && mode == PLAY ? rgb(120, 200, 255) : (type ? rgb(255, 120, 40) : rgb(255, 150, 50)), 1.0f, true);
        glow(e, 0.25f * scale, rgb(255, 240, 200), 1.0f, true);
    }
}

static void drawEnemy(const Enemy& e) {
    V3 p = v3(e.x, e.y, e.z);
    drawMesh(enemyMesh, p, 1.45f, -e.vx * 0.03f, 0.1f, clock * 1.2f + e.phase, 0.18f, e.flash > 0);
    float pulse = 0.7f + 0.3f * fsin(clock * 10 + e.phase);
    glow(add(p, v3(0, 0, -2.4f)), 1.2f * pulse, rgb(255, 60, 90), 1.0f, false);
    glow(add(p, v3(0, 0, -2.4f)), 0.45f, rgb(255, 220, 200), 1.0f, false);
}

static const float BOSS_SCALE = 2.6f, BOSS_PITCH = -0.42f;
static void drawBoss() {
    V3 p = v3(boss.x, boss.y, boss.z);
    float tilt = boss.dieT > 0 ? (1.8f - boss.dieT) * 0.4f : fsin(boss.t * 0.45f + 1.6f) * 0.08f;
    drawMesh(bossMesh, p, BOSS_SCALE, 0, BOSS_PITCH, tilt, 0.12f, boss.flash > 0);
    if (boss.dieT > 0) return;
    M3 R = rotation(0, BOSS_PITCH, tilt);
    float pulse = 0.75f + 0.25f * fsin(clock * 8);
    for (int s = -1; s <= 1; s += 2) {
        glow(add(p, apply(R, mul(v3(s * 5.9f, 1.25f, 3.5f), BOSS_SCALE))), 1.9f * pulse, rgb(255, 120, 60), 0.9f, false);
        glow(add(p, apply(R, mul(v3(s * 1.1f, -0.55f, -2.4f), BOSS_SCALE))), 0.8f * pulse, rgb(255, 60, 90), 1.0f, false);
    }
    glow(add(p, apply(R, mul(v3(0, 2.1f, 1.3f), BOSS_SCALE))), 0.7f, rgb(120, 255, 220), 0.8f, false);
}

// ---------------------------------------------------------------- radar ----
static const int RW = 96;
static u32 radarbuf[RW * RW];
static int radarContacts = 0;
static void radarDot(float x, float z, u32 c, int size) {
    if (z < -6 || z > 130) return;
    int px = RW / 2 + (int)(x / 26 * 44), py = 84 - (int)(z / 130 * 76);
    float dx = px - RW / 2, dy = py - RW / 2;
    if (dx * dx + dy * dy > 46 * 46) return;
    for (int j = 0; j < size; j++) for (int i = 0; i < size; i++) {
        int X = px + i - size / 2, Y = py + j - size / 2;
        if ((unsigned)X < RW && (unsigned)Y < RW) radarbuf[Y * RW + X] = c;
    }
    radarContacts++;
}
static void drawRadar() {
    radarContacts = 0;
    for (int y = 0; y < RW; y++) for (int x = 0; x < RW; x++) {
        float dx = x + 0.5f - RW / 2, dy = y + 0.5f - RW / 2, d = fsqrt(dx * dx + dy * dy);
        u32 c = 0;   // transparent outside
        if (d < 47) {
            c = rgb(6, 16, 20);
            if (fabs_(d - 46) < 0.8f || fabs_(d - 30) < 0.5f || fabs_(d - 15) < 0.5f) c = rgb(30, 90, 90);
            if (fabs_(dx) < 0.5f || fabs_(dy) < 0.5f) c = rgb(20, 60, 64);
            float sweep = clock * 2.2f, ang = 0;
            // sweep: brighten pixels near the rotating line
            float sx = fcos(sweep), sy = fsin(sweep), cr = dx * sy - dy * sx, dt2 = dx * sx + dy * sy;
            if (dt2 > 0 && fabs_(cr) < 1.2f) c = mix(c, rgb(60, 200, 190), 0.5f);
            (void)ang;
        }
        radarbuf[y * RW + x] = c;
    }
    if (inTrench || trenchA() - travel < 130) {   // trench walls
        float a = trenchA() - travel, b = trenchB() - travel;
        for (float z = fmax_(a, -6); z < fmin_(b, 130); z += 2) { radarDot(-WALL_X, z, rgb(255, 160, 50), 1); radarDot(WALL_X, z, rgb(255, 160, 50), 1); radarContacts -= 2; }
    }
    for (int i = 0; i < MAX_THINGS; i++) if (things[i].on) {
        const Thing& t = things[i];
        u32 c = t.kind == K_ROCK || t.kind == K_CRATE ? rgb(255, 190, 70) : rgb(110, 230, 255);
        radarDot(t.x, t.z, c, t.big ? 3 : 2);
    }
    for (int i = 0; i < MAX_ENEMIES; i++) if (enemies[i].on) radarDot(enemies[i].x, enemies[i].z, rgb(255, 70, 90), 3);
    for (int i = 0; i < MAX_TURRETS; i++) if (turrets[i].on) radarDot(turrets[i].side * WALL_X * 0.95f, turrets[i].z, rgb(255, 70, 90), 2);
    if (boss.on) { for (int k = -5; k <= 5; k++) radarDot(boss.x + k * 3.0f, boss.z, rgb(255, 70, 90), 3); radarContacts -= 10; }
    for (int i = 0; i < MAX_SHOTS; i++) if (shots[i].on) { radarDot(shots[i].x, shots[i].z, rgb(255, 120, 200), 1); radarContacts--; }
    // you
    int px = RW / 2 + (int)(plX / 26 * 44);
    for (int j = 0; j < 4; j++) for (int i = -j; i <= j; i++) { int X = px + i, Y = 82 + j; if ((unsigned)X < RW && (unsigned)Y < RW) radarbuf[Y * RW + X] = rgb(120, 255, 200); }
}

// ------------------------------------------------------------------ HUD ----
static void bar(int x, int y, int w, int h, float f, u32 fill, u32 back) {
    rect(x, y, w, h, back);
    rect(x, y, (int)(w * clampf(f, 0, 1)), h, fill);
}
static const char* timeText(char* out, float secs) {
    int s = (int)secs, m = s / 60; s %= 60;
    out[0] = (char)('0' + (m / 10) % 10); out[1] = (char)('0' + m % 10); out[2] = ':';
    out[3] = (char)('0' + s / 10); out[4] = (char)('0' + s % 10); out[5] = 0;
    return out;
}
static void drawBanners() {
    if (bannerT > 0) {
        float a = clampf(bannerT * 2, 0, 1);
        u32 c = mix(rgb(20, 10, 40), bannerCol, a);
        textCentered(bannerA, 92, 4, c);
        textCentered(bannerB, 118, 2, mix(rgb(20, 10, 40), rgb(230, 230, 255), a));
    }
    if (msgT > 0) textCentered(msgText, 140, 2, mix(rgb(20, 10, 40), msgCol, clampf(msgT * 3, 0, 1)));
}

static void drawHud() {
    char buf[48];
    text(withNumber(buf, "SCORE ", score), 8, 8, 2, rgb(255, 240, 200));
    int m = multiplier();
    if (m > 1) text(withNumber(buf, "X", m), 8, 24, 2, rgb(255, 200, 60));

    // armour and heat, top right
    float af = armor / maxArmor;
    u32 ac = af > 0.5f ? rgb(110, 240, 170) : (af > 0.25f ? rgb(255, 200, 60) : rgb(255, 80, 90));
    text("ARMOR", W - 98, 8, 1, rgb(190, 200, 230)); bar(W - 74, 8, 66, 5, af, ac, rgb(30, 30, 56));
    text("HEAT", W - 98, 17, 1, rgb(190, 200, 230));
    bar(W - 74, 17, 66, 5, heat / 100, overheated ? rgb(255, 80, 60) : mix(rgb(255, 200, 60), rgb(255, 80, 60), heat / 100), rgb(30, 30, 56));
    text(WEAPONS[weapon].name, W - 8 - textWidth(WEAPONS[weapon].name, 1), 27, 1, WEAPONS[weapon].col);
    if (powerT > 0) text("POWER-UP", W - 8 - textWidth("POWER-UP", 1), 36, 1, rgb(255, 225, 120));

    // destination, top centre (the mega ship's health when it's here)
    if (boss.on && boss.state == 1) {
        textCentered("MEGA SHIP", 8, 1, rgb(255, 120, 120));
        bar(W / 2 - 60, 16, 120, 5, boss.hp / boss.maxHp, rgb(255, 70, 90), rgb(50, 20, 30));
    } else {
        int n = 0; const char* nm = legIndex < NUM_WP ? wp(legIndex).name : "DEEP SPACE";
        const char* pre = "NEXT: "; while (pre[n]) { buf[n] = pre[n]; n++; }
        for (int i = 0; nm[i] && n < 40; i++) buf[n++] = nm[i];
        buf[n] = 0;
        textCentered(buf, 8, 1, rgb(160, 230, 255));
        bar(W / 2 - 50, 16, 100, 3, legProgress(), rgb(120, 230, 255), rgb(30, 30, 56));
    }

    if (autopilot) textCentered("AUTOPILOT // A.L.I.C.E. HAS THE CONTROLS", H - 12, 1, rgb(255, 190, 80));
    if (throttleNow < 0.05f) text("STOP", 8, H - 12, 1, rgb(160, 200, 255));
    else if (throttleNow > 0.9f) text("WARP", 8, H - 12, 1, rgb(255, 160, 255));
    if (rollCD <= 0 && combatMode) {} // roll ready: shown in the console
}

static void drawTitle() {
    char buf[40];
    textCentered("GALACTIC STARFIGHTER", 10, 4, rgb(255, 220, 90));
    textCentered("COMBAT NAV // SELECT YOUR SHIP", 36, 1, rgb(200, 210, 240));
    const char* name[2] = { "TYPE-045 SCOUT", "TYPE-045H HEAVY" };
    const char* sub[2] = { "BALANCED FRAME", "REINFORCED / SLOWER" };
    float spd[2] = { 0.85f, 0.58f }, pwr[2] = { 0.6f, 0.95f }, arm[2] = { 0.6f, 0.95f };
    for (int i = 0; i < 2; i++) {
        int cx = i == 0 ? 158 : 322;
        bool sel = shipType == i;
        u32 frame = sel ? rgb(255, 180, 60) : rgb(70, 90, 130);
        // card outline
        for (int x = cx - 78; x <= cx + 78; x++) { px(x, 48, frame); px(x, 184, frame); }
        for (int y = 48; y <= 184; y++) { px(cx - 78, y, frame); px(cx + 78, y, frame); }
        textAt(name[i], cx, 54, 1, sel ? rgb(255, 200, 90) : rgb(140, 220, 255));
        textAt(sub[i], cx, 64, 1, rgb(150, 160, 200));
        const char* lab[3] = { "SPEED", "POWER", "ARMOR" }; float val[3] = { spd[i], pwr[i], arm[i] };
        for (int k = 0; k < 3; k++) { text(lab[k], cx - 68, 152 + k * 10, 1, rgb(150, 160, 200)); bar(cx - 28, 152 + k * 10, 94, 4, val[k], sel ? rgb(255, 190, 80) : rgb(120, 220, 230), rgb(30, 30, 56)); }
    }
    for (int i = 0; i < 2; i++) {
        float x = i == 0 ? -4.9f : 4.9f;
        bool sel = shipType == i;
        drawShipAt(v3(x, 4.0f, 2), clock * (sel ? 1.2f : 0.5f) + i, -0.25f, 0, sel ? 1.15f : 1.0f, i);
    }
    textCentered(combatMode ? "MODE: COMBAT // ENEMIES ON" : "MODE: FREE FLIGHT // NO ENEMIES", 194, 1, combatMode ? rgb(255, 120, 120) : rgb(120, 255, 200));
    textCentered("< > CHOOSE SHIP    C / VIEW BUTTON: CHANGE MODE", 205, 1, rgb(150, 160, 200));
    if (((int)(clock * 2.5f)) & 1) textCentered("PRESS SPACE / A / TAP TO LAUNCH", 220, 2, rgb(255, 255, 255));
    if (best > 0) textCentered(withNumber(buf, "BEST ", best), 244, 2, rgb(150, 160, 200));
}

static void drawDebrief() {
    char buf[40], t[8];
    textCentered("SHIP DISABLED", 34, 4, rgb(255, 90, 110));
    textCentered("HULL INTEGRITY CRITICAL // MISSION DEBRIEF", 60, 1, rgb(200, 210, 240));
    const char* lab[4] = { "FINAL SCORE", "TARGETS DESTROYED", "FARTHEST WAYPOINT", "TIME SURVIVED" };
    for (int i = 0; i < 4; i++) {
        int y = 80 + i * 17;
        text(lab[i], 140, y, 1, rgb(150, 170, 210));
        const char* v = buf;
        if (i == 0) withNumber(buf, "", score);
        else if (i == 1) withNumber(buf, "", kills);
        else if (i == 2) v = farthest >= 0 ? wp(farthest).name : "-";
        else v = timeText(t, playTime);
        text(v, 340 - textWidth(v, 1), y, 1, rgb(120, 255, 220));
        for (int x = 140; x < 340; x++) blendPx(x, y + 9, rgb(120, 60, 80), 0.6f);
    }
    if (newBest) textCentered("NEW BEST!", 156, 2, rgb(255, 210, 60));
    else textCentered(withNumber(buf, "BEST ", best), 156, 2, rgb(150, 160, 200));
    if (modeTimer > 0.8f && (((int)(clock * 2.5f)) & 1)) textCentered("SPACE / A: REINITIALIZE", 184, 2, rgb(255, 255, 255));
    textCentered("ESC / B: SHIP SELECT", 206, 1, rgb(150, 160, 200));
}

static void render() {
    int shakeX = 0, shakeY = 0;
    if (shake > 0 && optShake > 0) { shakeX = (int)frange(-4, 4); shakeY = (int)frange(-4, 4); }
    cxs = W / 2 + shakeX; cys = H / 2 + shakeY;
    for (int i = 0; i < W * H; i++) zb[i] = 0;

    drawWorldBackground(shakeY);
    drawDestination(shakeX, shakeY);
    bool live = mode == PLAY || mode == PAUSED;
    if (live || mode == OVER) drawTrench();

    bool shipVisible = live && (invuln <= 0 || ((int)(clock * 12) & 1));
    if (live) shadow(plX, 0, 1.6f);
    for (int i = 0; i < MAX_THINGS; i++) if (things[i].on) shadow(things[i].x, things[i].z, things[i].big ? 2.6f : 1.3f);
    for (int i = 0; i < MAX_ENEMIES; i++) if (enemies[i].on) shadow(enemies[i].x, enemies[i].z, 3.0f);
    if (boss.on) shadow(boss.x, boss.z, 9.0f);

    float S = worldSpeed();
    for (int i = 0; i < NUM_DUST && optDust > 0; i++) {
        V3 a = v3(dust[i].x, dust[i].y, dust[i].z);
        line3(a, add(a, v3(0, 0, S * 0.035f)), rgb(150, 150, 220), 0.5f, false);
    }
    for (int i = 0; i < MAX_THINGS; i++) {
        const Thing& t = things[i];
        if (!t.on) continue;
        if (t.kind == K_STAR) glow(v3(t.x, t.y, t.z), 2.0f, rgb(255, 190, 60), 0.5f, false);
        if (t.kind == K_CRATE) glow(v3(t.x, t.y, t.z), 2.2f, t.variant == 0 ? rgb(255, 80, 70) : (t.variant == 1 ? rgb(80, 255, 140) : rgb(255, 210, 80)), 0.45f, false);
    }

    // solid objects
    for (int i = 0; i < MAX_THINGS; i++) {
        const Thing& t = things[i];
        if (!t.on) continue;
        V3 p = v3(t.x, t.y, t.z);
        if (t.kind == K_STAR) drawMesh(starMesh, p, 1.0f, t.ay, 0, 0, 0.45f, false);
        else if (t.kind == K_ROCK) drawMesh(rockMesh[t.variant], p, t.big ? 2.6f : 1.5f, t.ay, t.ax, t.az, 0, t.flash > 0);
        else if (t.kind == K_CRATE) drawMesh(crateMesh[t.variant], p, 1.0f, t.ay * 0.6f, t.ax * 0.4f, 0, 0.25f, t.flash > 0);
    }
    for (int i = 0; i < MAX_TURRETS; i++) {
        const Turret& u = turrets[i];
        if (!u.on) continue;
        V3 p = v3(u.side * (WALL_X - 0.75f), u.y, u.z);
        drawMesh(turretMesh, p, 1.0f, u.side * 0.55f, 0, 0, 0.05f, u.flash > 0);
        glow(add(p, v3(-u.side * 0.6f, 0.1f, -1.6f)), 0.5f, rgb(255, 60, 80), 1.0f, false);
    }
    for (int i = 0; i < MAX_ENEMIES; i++) if (enemies[i].on) drawEnemy(enemies[i]);
    if (boss.on) drawBoss();
    if (shipVisible) {
        float r = plRoll;
        if (rollOn) { float p = rollT / ROLL_DUR, s = p * p * (3 - 2 * p); r += -rollDir * TAU * s; }
        drawShipAt(v3(plX, plY, 0), 0, plPitch, r, 0.85f, shipType);
        if (rollOn) glow(v3(plX, plY, 0), 3.0f, rgb(120, 230, 255), 0.35f, false);
        if (powerT > 0) glow(v3(plX, plY, 0), 2.6f, rgb(255, 220, 120), 0.3f + 0.15f * fsin(clock * 12), false);
    }

    // hearts (flat sprites that face you)
    for (int i = 0; i < MAX_THINGS; i++) {
        const Thing& t = things[i];
        if (!t.on || t.kind != K_HEART) continue;
        V3 p = v3(t.x, t.y + fsin(clock * 4 + t.ax) * 0.2f, t.z);
        P2 q = project(p);
        if (!q.ok) continue;
        glow(p, 1.8f, rgb(255, 80, 120), 0.6f, true);
        int s = (int)clampf(F * q.iz * 0.32f, 1, 7);
        heartSprite((int)q.x - (7 * s) / 2, (int)q.y - 3 * s, s, q.iz);
    }

    // lasers, muzzle flashes, enemy fire
    for (int i = 0; i < MAX_LASERS; i++) {
        const Laser& L = lasers[i];
        if (!L.on) continue;
        V3 a = v3(L.x, L.y, L.z);
        u32 c = WEAPONS[L.w].col;
        if (L.w == 3) { glow(a, 0.9f, c, 1.0f, true); glow(a, 0.35f, rgb(255, 250, 220), 1.0f, true); continue; }
        float len = L.w == 2 ? 6.0f : (L.w == 0 ? 2.5f : 4.0f);
        line3(a, add(a, v3(0, 0, -len)), c, 0.9f, true);
        line3(a, add(a, v3(0, 0, -len * 0.4f)), rgb(255, 255, 255), L.w == 2 ? 1.0f : 0.7f, true);
        if (L.w == 2) line3(add(a, v3(0.12f, 0, 0)), add(a, v3(0.12f, 0, -len)), c, 0.6f, true);
    }
    if (shipVisible) {
        u32 mc = WEAPONS[weapon].col;
        if (muzzleL > 0) glow(v3(plX - 1.25f, plY, 0.8f), 0.6f, mc, 1.0f, false);
        if (muzzleR > 0) glow(v3(plX + 1.25f, plY, 0.8f), 0.6f, mc, 1.0f, false);
    }
    for (int i = 0; i < MAX_SHOTS; i++) {
        const Shot& q = shots[i];
        if (!q.on) continue;
        V3 p = v3(q.x, q.y, q.z);
        u32 c = q.kind == 0 ? rgb(255, 50, 110) : (q.kind == 1 ? rgb(255, 70, 40) : rgb(255, 140, 30));
        glow(p, q.kind == 2 ? 1.3f : 1.0f, c, 0.9f, true);
        glow(p, 0.38f, rgb(255, 230, 240), 1.0f, true);
    }

    for (int i = 0; i < MAX_PARTS; i++) {
        const Particle& q = parts[i];
        if (!q.on) continue;
        P2 p = project(v3(q.x, q.y, q.z));
        if (!p.ok) continue;
        float a = q.life / q.max;
        int s = (int)clampf(F * p.iz * 0.09f, 1, 3);
        for (int b = 0; b < s; b++) for (int c = 0; c < s; c++) {
            int X = (int)p.x + c, Y = (int)p.y + b;
            if ((unsigned)X < (unsigned)W && (unsigned)Y < (unsigned)H && p.iz >= zb[Y * W + X]) addPx(X, Y, q.c, a);
        }
    }

    // aiming reticle
    if (mode == PLAY && shipVisible && optReticle > 0) {
        for (int k = 0; k < 2; k++) {
            P2 q = project(v3(plX, plY, k == 0 ? 25.0f : 55.0f));
            if (!q.ok) continue;
            int r = k == 0 ? 6 : 4, x = (int)q.x, y = (int)q.y;
            u32 c = overheated ? rgb(255, 90, 70) : rgb(120, 255, 190);
            for (int i = -r; i <= r; i++) {
                if (i > -r / 2 && i < r / 2) continue;
                blendPx(x + i, y - r, c, 0.75f); blendPx(x + i, y + r, c, 0.75f);
                blendPx(x - r, y + i, c, 0.75f); blendPx(x + r, y + i, c, 0.75f);
            }
            blendPx(x, y, c, 0.9f);
        }
    }

    // destination label beside the planet
    if (live && !(boss.on && boss.state == 1)) {
        const char* nm = legIndex < NUM_WP ? wp(legIndex).name : "DEEP SPACE";
        int lx = (int)(W * 0.72f) + shakeX, ly = (int)(horizonRow * 0.55f) + shakeY + 4 + (int)((10 + 34 * legProgress() * legProgress()) * wp(legIndex).size + 4);
        if (!inTrench) {
            textAt(nm, lx, ly, 1, rgb(160, 240, 255));
            textAt(legIndex < NUM_WP ? wp(legIndex).dist : "UNCHARTED", lx, ly + 8, 1, rgb(110, 140, 190));
        }
    }

    if (flash > 0 && optFlash > 0) { float a = flash * 1.1f; for (int i = 0; i < W * H; i++) fb[i] = mix(fb[i], rgb(255, 40, 70), a * 0.4f); }
    if (bombFlash > 0) { float a = clampf(bombFlash * 1.6f, 0, 1) * (optFlash > 0 ? 1 : 0.25f); for (int i = 0; i < W * H; i++) fb[i] = mix(fb[i], rgb(255, 245, 230), a * 0.85f); }

    if ((mode == PLAY || mode == PAUSED) && optPixelHud > 0) drawHud();
    if (mode == PLAY || mode == PAUSED) drawBanners();   // big centre messages always show; the page can draw the rest of the HUD
    if (mode == PAUSED) {
        for (int i = 0; i < W * H; i++) fb[i] = mix(fb[i], rgb(6, 6, 20), 0.55f);
    } else if (mode == TITLE) drawTitle();
    else if (mode == OVER) { for (int i = 0; i < W * H; i++) fb[i] = mix(fb[i], rgb(6, 4, 16), 0.5f); drawDebrief(); }
    drawRadar();
}

// ------------------------------------------------------------ lifecycle ----
static void clearWorld() {
    for (int k = 0; k < MAX_THINGS; k++) things[k].on = false;
    for (int k = 0; k < MAX_LASERS; k++) lasers[k].on = false;
    for (int k = 0; k < MAX_ENEMIES; k++) enemies[k].on = false;
    for (int k = 0; k < MAX_TURRETS; k++) turrets[k].on = false;
    for (int k = 0; k < MAX_SHOTS; k++) shots[k].on = false;
    for (int k = 0; k < MAX_PARTS; k++) parts[k].on = false;
    boss.on = false;
}

static void startGame() {
    clearWorld();
    mode = PLAY; score = 0; combo = 0; kills = 0;
    maxArmor = shipType == 1 ? 160 : 100; armor = maxArmor;
    heat = 0; overheated = false; weapon = 1; throttleSet = throttleNow = 0.35f; boostFuel = 1; boosting = false;
    items[0] = items[1] = items[2] = 0;
    legIndex = 0; farthest = -1; travel = 0; legStart = 0; bossSpawned = false; inTrench = false;
    playTime = 0; spawnTimer = 0.4f; enemyTimer = 1; turretTimer = 0; invuln = 0; powerT = 0;
    newBest = false; firstKill = false; lowWarned = false;
    rollOn = false; rollCD = 0;
    plX = plY = plVX = plVY = plRoll = plPitch = 0;
    fireCooldown = 0.3f;
    bannerT = 0; msgT = 0;
    sfxStart();
    musicPos = -8;
    banner("LAUNCH", "NEXT STOP: MERCURY", rgb(120, 230, 255), 2.2f);
    event(EV_LAUNCH, shipType);
}

// ============================================================ public API ====
EXPORT(init) void init(u32 s) {
    seed = s ? s : 1;
    cosP = fcos(CAM_PITCH); sinP = fsin(CAM_PITCH);
    buildShip(shipMesh[0], false); buildShip(shipMesh[1], true);
    buildEnemy(); buildStar(); buildBoss(); buildTurret(); buildCrates();
    for (int i = 0; i < 3; i++) buildRock(rockMesh[i]);
    buildSky();
    for (int i = 0; i < NUM_DUST; i++) { dust[i].x = frange(-22, 22); dust[i].y = frange(FLOOR_Y + 0.5f, 12); dust[i].z = frange(0, SPAWN_Z); }
}

EXPORT(set_pointer) void set_pointer(float nx, float ny, int active) {
    touchOn = active != 0;
    touchX = clampf(nx * 11, -MAX_X, MAX_X);
    touchY = clampf(-ny * 6 + 0.6f, MIN_Y, MAX_Y);
}

// Commands from the page (console buttons, keys, A.L.I.C.E.).
enum { CMD_ITEM = 1, CMD_WEAPON, CMD_CYCLE, CMD_THROTTLE, CMD_ROLL, CMD_AUTOPILOT, CMD_PAUSE, CMD_SHIP, CMD_COMBAT, CMD_LAUNCH, CMD_MENU, CMD_RESTART, CMD_SET_PAUSE, CMD_THROTTLE_SET };
EXPORT(cmd) int cmd(int c, int a) {
    switch (c) {
        case CMD_ITEM:     useItem(a); return 1;
        case CMD_WEAPON:   if (mode == PLAY) setWeapon(a); return 1;
        case CMD_CYCLE:    if (mode == PLAY) setWeapon(weapon + a); return 1;
        case CMD_THROTTLE: if (mode == PLAY && a >= 0 && a <= 3 && PRESETS[a] != throttleSet) { throttleSet = PRESETS[a]; sfxClick(); event(EV_THROTTLE, a); } return 1;
        case CMD_THROTTLE_SET: if (mode == PLAY) throttleSet = clampf(a / 100.0f, 0, 1); return 1;
        case CMD_ROLL:     startRoll(a); return 1;
        case CMD_AUTOPILOT:
            if ((mode == TITLE || mode == OVER) && a != 0) { startGame(); autopilot = 1; event(EV_AP_ON); return 1; }
            if (mode != PLAY) return 0;
            { int on = a == 2 ? !autopilot : a; if (on != autopilot) { autopilot = on; sfxClick(); event(on ? EV_AP_ON : EV_AP_OFF); } }
            return 1;
        case CMD_PAUSE:
            if (mode == PLAY) { mode = PAUSED; sfxClick(); } else if (mode == PAUSED) { mode = PLAY; sfxClick(); }
            return 1;
        case CMD_SHIP:     if (mode == TITLE) { shipType = a ? 1 : 0; sfxSwitch(); } return 1;
        case CMD_COMBAT:   if (mode == TITLE) { combatMode = a == 2 ? !combatMode : a; sfxSwitch(); } return 1;
        case CMD_LAUNCH:   if (mode == TITLE || (mode == OVER && modeTimer > 0.8f)) startGame(); return 1;
        case CMD_MENU:     if (mode != TITLE) { clearWorld(); mode = TITLE; autopilot = 0; modeTimer = 0; sfxClick(); } return 1;
        case CMD_RESTART:  startGame(); return 1;
        case CMD_SET_PAUSE: if (a && mode == PLAY) mode = PAUSED; else if (!a && mode == PAUSED) mode = PLAY; return 1;
    }
    return 0;
}

EXPORT(tick) void tick(float dt, int input) {
    if (dt > 0.05f) dt = 0.05f;
    if (dt < 0) dt = 0;
    clock += dt; modeTimer += dt;
    bool pressed = (input & IN_FIRE) && !(prevInput & IN_FIRE);
    bool leftEdge = (input & IN_LEFT) && !(prevInput & IN_LEFT), rightEdge = (input & IN_RIGHT) && !(prevInput & IN_RIGHT);
    prevInput = input;
    if (bannerT > 0) bannerT -= dt;
    if (msgT > 0) msgT -= dt;

    if (mode == PAUSED) { render(); return; }

    float S = worldSpeed();
    scrollZ += S * dt;
    if (scrollZ > 8000) scrollZ -= 8000;
    for (int i = 0; i < NUM_DUST; i++) {
        dust[i].z -= S * 1.3f * dt;
        if (dust[i].z < camZ + 1) { dust[i].z += SPAWN_Z - camZ; dust[i].x = frange(-22, 22); dust[i].y = frange(FLOOR_Y + 0.5f, 12); }
    }
    for (int i = 0; i < MAX_PARTS; i++) {
        Particle& q = parts[i];
        if (!q.on) continue;
        q.x += q.vx * dt; q.y += q.vy * dt; q.z += (q.vz - S * 0.4f) * dt;
        q.vy -= 6 * dt;
        q.life -= dt; if (q.life <= 0) q.on = false;
    }
    if (shake > 0) shake -= dt;
    if (flash > 0) flash -= dt;
    if (bombFlash > 0) bombFlash -= dt;
    if (muzzleL > 0) muzzleL -= dt;
    if (muzzleR > 0) muzzleR -= dt;

    if (mode == TITLE) {
        if (leftEdge && shipType != 0) { shipType = 0; sfxSwitch(); }
        if (rightEdge && shipType != 1) { shipType = 1; sfxSwitch(); }
        if (pressed) startGame();
    } else if (mode == PLAY) {
        int steps = (int)(dt * 120) + 1;
        for (int i = 0; i < steps && mode == PLAY; i++) updatePlay(dt / steps, input);
    } else {
        for (int i = 0; i < MAX_THINGS; i++) if (things[i].on) { things[i].z -= S * dt; if (things[i].z < camZ + 2) things[i].on = false; }
        for (int i = 0; i < MAX_SHOTS; i++) if (shots[i].on) { shots[i].z += shots[i].vz * dt; if (shots[i].z < camZ) shots[i].on = false; }
        for (int i = 0; i < MAX_ENEMIES; i++) if (enemies[i].on) { enemies[i].z += 30 * dt; enemies[i].y += 8 * dt; if (enemies[i].z > 200) enemies[i].on = false; }
        for (int i = 0; i < MAX_TURRETS; i++) if (turrets[i].on) { turrets[i].z -= S * dt; if (turrets[i].z < camZ + 2) turrets[i].on = false; }
        for (int i = 0; i < MAX_LASERS; i++) if (lasers[i].on) { lasers[i].z += 200 * dt; if (lasers[i].z > 180) lasers[i].on = false; }
        if (boss.on) { boss.z += 20 * dt; if (boss.z > 220) boss.on = false; }
        travel += S * dt;
        if (pressed && modeTimer > 0.8f) startGame();
    }

    float tx = mode == PLAY ? plX * 0.45f * optCamFollow : 0, ty = mode == PLAY ? 3.4f + plY * 0.35f * optCamFollow : 3.4f;
    camX += (tx - camX) * fmin_(1, dt * 5);
    camY += (ty - camY) * fmin_(1, dt * 5);
    render();
}

// Live telemetry for the page's console and A.L.I.C.E.
static float stateBuf[48];
EXPORT(state) float* state() {
    float* s = stateBuf;
    s[0] = (float)mode; s[1] = (float)score; s[2] = armor; s[3] = maxArmor; s[4] = heat; s[5] = overheated;
    int pi = 0; for (int i = 1; i < 4; i++) if (fabs_(PRESETS[i] - throttleSet) < fabs_(PRESETS[pi] - throttleSet)) pi = i;
    s[6] = (float)weapon; s[7] = (float)pi; s[8] = worldSpeed(); s[9] = (float)legIndex; s[10] = legProgress();
    s[11] = (float)items[0]; s[12] = (float)items[1]; s[13] = (float)items[2]; s[14] = powerT;
    s[15] = boss.on && boss.dieT <= 0 ? 1.0f : 0.0f; s[16] = boss.on ? boss.hp / boss.maxHp : 0;
    s[17] = inTrench; s[18] = (float)autopilot; s[19] = (float)shipType; s[20] = (float)combatMode;
    s[21] = (float)kills; s[22] = playTime; s[23] = (float)radarContacts; s[24] = (float)apKind; s[25] = apRange;
    s[26] = (float)farthest; s[27] = (float)multiplier(); s[28] = rollCD > 0 ? rollCD : 0; s[29] = (float)enemyCount();
    int tur = 0; for (int i = 0; i < MAX_TURRETS; i++) tur += turrets[i].on; s[30] = (float)tur;
    int rocks = 0; for (int i = 0; i < MAX_THINGS; i++) rocks += things[i].on && things[i].kind == K_ROCK; s[31] = (float)rocks;
    s[32] = (float)best; s[33] = (float)combo; s[34] = rollOn; s[35] = (trenchA() - travel);
    s[36] = throttleSet; s[37] = throttleNow; s[38] = boostFuel; s[39] = boosting; s[40] = plVX / shipSpeed(); s[41] = plVY / shipSpeed(); s[42] = (float)(shipType);
    return s;
}
EXPORT(events) int* events() { return &evBuf[0][0]; }
EXPORT(event_count) int event_count() { return evCount; }
EXPORT(events_clear) void events_clear() { evCount = 0; }
EXPORT(radar) u32* radar() { return radarbuf; }
EXPORT(radar_size) int radar_size() { return RW; }

EXPORT(audio_init) void audio_init(float rate) {
    sampleRate = rate;
    float f = 8.1757989f;
    for (int i = 0; i < 128; i++) { midiHz[i] = f; f *= 1.0594631f; }
}
EXPORT(set_music) void set_music(int on) { musicOn = on != 0; }
EXPORT(audio_render) float* audio_render(int n) {
    if (n > AUDIO_BUF) n = AUDIO_BUF;
    float dt = 1 / sampleRate;
    float stepsPerSample = (118.0f / 60.0f * 4) / sampleRate;
    bool playMusic = musicOn && mode == PLAY;
    for (int i = 0; i < n; i++) {
        if (playMusic) {
            int before = (int)musicPos;
            musicPos += stepsPerSample;
            if ((int)musicPos != before) { makingMusic = true; musicStep((int)musicPos); makingMusic = false; }
        }
        float m = 0;
        for (int v = 0; v < MAX_VOICES; v++) if (voices[v].on) m += voiceSample(voices[v], dt) * (voices[v].music ? musicVolume : sfxVolume);
        lowpass += (m - lowpass) * 0.45f;
        float out = lowpass * 1.4f;
        audioOut[i] = out > 1 ? 1 : (out < -1 ? -1 : out);
    }
    return audioOut;
}

// Settings: 0 shake, 1 flashes, 2 particles, 3 speed dust, 4 difficulty, 5 reticle, 6 invert Y,
// 7 effects volume, 8 music volume, 9 touch auto-fire, 10 camera follow, 11 draw the built-in pixel HUD.
EXPORT(set_option) void set_option(int id, float v) {
    switch (id) {
        case 0: optShake = v; break;       case 1: optFlash = v; break;
        case 2: optParticles = clampf(v, 0.2f, 2); break;   case 3: optDust = v; break;
        case 4: optDifficulty = (int)v; break;              case 5: optReticle = v; break;
        case 6: optInvertY = v; break;     case 7: sfxVolume = clampf(v, 0, 1); break;
        case 8: musicVolume = clampf(v, 0, 1); break;       case 9: optTouchFire = v; break;
        case 10: optCamFollow = clampf(v, 0, 1); break;
        case 11: optPixelHud = v; break;
    }
}

EXPORT(set_analog) void set_analog(float x, float y, int active) {
    padOn = active != 0; padX = clampf(x, -1, 1); padY = clampf(y, -1, 1);
}

EXPORT(framebuffer) u32* framebuffer() { return fb; }
EXPORT(width) int width() { return W; }
EXPORT(height) int height() { return H; }
EXPORT(get_best) int get_best() { return best; }
EXPORT(set_best) void set_best(int b) { if (b > best) best = b; }
