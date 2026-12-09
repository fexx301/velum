/*
 * Host trainer for VELUM's small planner network (velum_policy.h).
 * Imitation learning with DAgger: roll out the expert on random scenes (the gate is the real
 * velum_filter, the plant the same 1 ms model as velum-safetyd), train the network to match
 * the expert's heading, then repeatedly roll out the *network* and label the states it visits
 * with the expert's heading. Evaluates expert / network / no-feedback on held-out scenes and
 * writes velum_policy_weights.h.
 *
 * Build: cc -O2 -o train_policy train_policy.c -lm && ./train_policy [velum_policy_weights.h]
 * Feedback ablation: ./train_policy --blind [out.h] trains the same way, but the network never sees
 * QNX's refusal flag, h or normal; it writes weights only if given a path.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "velum_sim.h"
#include "velum_maps.h"

static const struct velum_params K = { .vmax = 150.0, .amax = 500.0, .alpha = 2.0, .dt_max = 0.010 };
static const double CRUISE = 150.0;

static uint64_t rng = 88172645463325252ull;
static double urand(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (rng >> 11) * (1.0 / 9007199254740992.0); }
static double urange(double a, double b) { return a + (b - a) * urand(); }

static struct sim_task random_task(void)
{
    struct sim_task t;
    memset(&t, 0, sizeof t);
    sim_arena(&t.sc);
    for (;;) {
        t.sc.nzones = urand() < 0.7 ? 1 : 2;
        for (int i = 0; i < t.sc.nzones; i++)
            t.sc.z[i] = (struct velum_zone){ urange(650, 1350), urange(250, 750), urange(110, 240), 0.0, 0.0 };
        t.sx = urange(120, 320); t.sy = urange(150, 850);
        t.bx = urange(1680, 1880); t.by = urange(150, 850);
        struct velum_plant2 a = { t.sx, t.sy, 0, 0, VM_TRACK }, b = { t.bx, t.by, 0, 0, VM_TRACK };
        if (velum_clearance(&a, &t.sc) > 100 && velum_clearance(&b, &t.sc) > 100) return t;
    }
}

/* Dataset: features and expert headings, as float. */
static float *DX, *DY;
static long DN, DCAP;
static void add_sample(const double f[VP_IN], double hx, double hy)
{
    if (DN == DCAP) {
        DCAP = DCAP ? DCAP * 2 : 1 << 16;
        DX = realloc(DX, sizeof(float) * VP_IN * DCAP);
        DY = realloc(DY, sizeof(float) * VP_OUT * DCAP);
        if (!DX || !DY) { fprintf(stderr, "out of memory\n"); exit(1); }
    }
    for (int j = 0; j < VP_IN; j++) DX[DN * VP_IN + j] = (float)f[j];
    DY[DN * VP_OUT] = (float)hx; DY[DN * VP_OUT + 1] = (float)hy;
    DN++;
}

static void record(const double f[VP_IN], double ex, double ey) { add_sample(f, ex, ey); }

static struct sim_result rollout(enum sim_planner pl, const struct vp_net *n, const struct sim_task *t, int rec, int every)
{
    return sim_run(pl, SAFETY_CBF, n, t, &K, CRUISE, 40.0, rec ? record : NULL, every);
}

/* ---- training: Adam on mean squared error of the raw outputs ---- */
static struct vp_net net, m, v;
#define NP ((int)(sizeof(struct vp_net) / sizeof(float)))
/* The trainer treats the net as a flat float array; the layout must stay exactly that. */
_Static_assert(sizeof(struct vp_net) == (VP_H * VP_IN + VP_H + VP_H * VP_H + VP_H + VP_OUT * VP_H + VP_OUT) * sizeof(float),
               "struct vp_net must be densely packed floats (498 for 11-16-16-2)");

static void init_net(void)
{
    float *w = (float *)&net;
    for (int i = 0; i < NP; i++) w[i] = (float)((urand() * 2 - 1) * 0.3);
    memset(&m, 0, sizeof m); memset(&v, 0, sizeof v);
}

static double train(int epochs, double lr)
{
    struct vp_net g;
    long *idx = malloc(sizeof(long) * DN);
    for (long i = 0; i < DN; i++) idx[i] = i;
    static long step = 0;
    double loss = 0;
    for (int e = 0; e < epochs; e++) {
        for (long i = DN - 1; i > 0; i--) { long j = (long)(urand() * (i + 1)); long t = idx[i]; idx[i] = idx[j]; idx[j] = t; }
        loss = 0;
        for (long b0 = 0; b0 < DN; b0 += 64) {
            long b1 = b0 + 64 < DN ? b0 + 64 : DN;
            memset(&g, 0, sizeof g);
            for (long s = b0; s < b1; s++) {
                double f[VP_IN], a1[VP_H], a2[VP_H], o[VP_OUT], d3[VP_OUT], d2[VP_H], d1[VP_H];
                for (int j = 0; j < VP_IN; j++) f[j] = DX[idx[s] * VP_IN + j];
                double hx, hy;
                vp_forward(&net, f, &hx, &hy, a1, a2);
                for (int i = 0; i < VP_OUT; i++) {           /* raw output (before normalising) */
                    double z = net.b3[i];
                    for (int j = 0; j < VP_H; j++) z += net.w3[i][j] * a2[j];
                    o[i] = z;
                    d3[i] = o[i] - DY[idx[s] * VP_OUT + i];
                    loss += d3[i] * d3[i];
                }
                for (int j = 0; j < VP_H; j++) {
                    double s2 = 0;
                    for (int i = 0; i < VP_OUT; i++) { g.w3[i][j] += (float)(d3[i] * a2[j]); s2 += d3[i] * net.w3[i][j]; }
                    d2[j] = s2 * (1 - a2[j] * a2[j]);
                }
                for (int i = 0; i < VP_OUT; i++) g.b3[i] += (float)d3[i];
                for (int j = 0; j < VP_H; j++) {
                    double s1 = 0;
                    for (int i = 0; i < VP_H; i++) { g.w2[i][j] += (float)(d2[i] * a1[j]); s1 += d2[i] * net.w2[i][j]; }
                    d1[j] = s1 * (1 - a1[j] * a1[j]);
                }
                for (int i = 0; i < VP_H; i++) g.b2[i] += (float)d2[i];
                for (int i = 0; i < VP_H; i++) {
                    for (int j = 0; j < VP_IN; j++) g.w1[i][j] += (float)(d1[i] * f[j]);
                    g.b1[i] += (float)d1[i];
                }
            }
            step++;
            float *w = (float *)&net, *gw = (float *)&g, *mw = (float *)&m, *vw = (float *)&v;
            double n = (double)(b1 - b0), c1 = 1 - pow(0.9, step), c2 = 1 - pow(0.999, step);
            for (int i = 0; i < NP; i++) {
                double gi = gw[i] / n;
                mw[i] = (float)(0.9 * mw[i] + 0.1 * gi);
                vw[i] = (float)(0.999 * vw[i] + 0.001 * gi * gi);
                w[i] -= (float)(lr * (mw[i] / c1) / (sqrt(vw[i] / c2) + 1e-8));
            }
        }
        loss /= (double)DN;
    }
    free(idx);
    return loss;
}

static void evaluate(const char *label, uint64_t seed, int n)
{
    uint64_t saved = rng;
    const char *names[] = { "expert", "network", "nofeedback" };
    printf("%s (%d held-out scenes):\n", label, n);
    for (int k = 0; k < 3; k++) {
        rng = seed;
        int ok = 0, refused = 0, cmds = 0;
        double tsum = 0, worst = INFINITY;
        for (int i = 0; i < n; i++) {
            struct sim_task t = random_task();
            struct sim_result r = rollout((enum sim_planner)k, &net, &t, 0, 1);
            if (r.reached) { ok++; tsum += r.time_s; }
            refused += r.interventions; cmds += r.cmds;
            if (r.min_clear < worst) worst = r.min_clear;
        }
        printf("  %-10s reached %3d/%d, mean time %5.2f s, zone refusals %5.2f%% of commands, min clearance %.1f mm\n",
               names[k], ok, n, ok ? tsum / ok : 0.0, 100.0 * refused / (cmds ? cmds : 1), worst);
    }
    rng = saved;
}

/* The network just trained on bench.c's maps: the same 50 starts per map (y = 500 +/- 150, same seeds) plus head-on. */
static void evaluate_maps(void)
{
    uint64_t saved = rng;
    const char *maps[] = { "open", "bay", "narrow", "offset", "blocked" };
    printf("benchmark maps, network (bench.c's 50 starts + head-on):\n");
    printf("| map | reached | mean time, reached (s) | zone refusals / run | stopped (s / run) | min clearance (mm) | head-on (y=500) |\n|---|---|---|---|---|---|---|\n");
    for (int mi = 0; mi < 5; mi++) {
        rng = 0x9E3779B97F4A7C15ull + (uint64_t)mi;                  /* bench.c's seed for this map */
        int ok = 0, refusals = 0;
        double tsum = 0, stopped = 0, worst = INFINITY;
        char head[64];
        for (int i = 0; i <= 50; i++) {
            struct sim_task t;
            memset(&t, 0, sizeof t);
            velum_map(maps[mi], &t.sc);
            t.sx = 150.0; t.sy = i < 50 ? 500.0 + (urand() * 2 - 1) * 150.0 : 500.0; t.bx = 1850.0; t.by = 500.0;
            struct sim_result r = sim_run(SIM_NET, SAFETY_CBF, &net, &t, &K, CRUISE, 60.0, NULL, 1);
            if (r.min_clear < worst) worst = r.min_clear;
            if (i == 50) {
                if (r.reached) snprintf(head, sizeof head, "reached, %.1f s", r.time_s);
                else snprintf(head, sizeof head, "held (%.1f s stopped)", r.stopped_s);
            } else {
                ok += r.reached; refusals += r.interventions; stopped += r.stopped_s;
                if (r.reached) tsum += r.time_s;
            }
        }
        printf("| %s | %d/50 | %.2f | %.1f | %.2f | %.1f | %s |\n", maps[mi], ok, ok ? tsum / ok : 0.0, refusals / 50.0,
               stopped / 50.0, worst, head);
    }
    rng = saved;
}

static void put_vec(FILE *fp, const float *v, int n, const char *indent)
{
    fprintf(fp, "%s{ ", indent);
    for (int i = 0; i < n; i++) fprintf(fp, "%.9gf%s", v[i], i + 1 < n ? ", " : " }");
}

static void put_mat(FILE *fp, const char *name, const float *m, int rows, int cols)
{
    fprintf(fp, "    .%s = {\n", name);
    for (int r = 0; r < rows; r++) { put_vec(fp, m + r * cols, cols, "        "); fprintf(fp, "%s\n", r + 1 < rows ? "," : ""); }
    fprintf(fp, "    },\n");
}

static void put_bias(FILE *fp, const char *name, const float *v, int n)
{
    fprintf(fp, "    .%s = ", name);
    put_vec(fp, v, n, "");
    fprintf(fp, ",\n");
}

static void write_weights(const char *path)
{
    FILE *fp = fopen(path, "w");
    if (!fp) { perror(path); exit(1); }
    fprintf(fp, "/* Generated by train_policy.c: VELUM planner network (%d -> %d -> %d -> %d, tanh). Do not edit. */\n", VP_IN, VP_H, VP_H, VP_OUT);
    fprintf(fp, "#ifndef VELUM_POLICY_WEIGHTS_H\n#define VELUM_POLICY_WEIGHTS_H\n#include \"velum_policy.h\"\nstatic const struct vp_net VP_NET = {\n");
    put_mat(fp, "w1", &net.w1[0][0], VP_H, VP_IN);  put_bias(fp, "b1", net.b1, VP_H);
    put_mat(fp, "w2", &net.w2[0][0], VP_H, VP_H);   put_bias(fp, "b2", net.b2, VP_H);
    put_mat(fp, "w3", &net.w3[0][0], VP_OUT, VP_H); put_bias(fp, "b3", net.b3, VP_OUT);
    fprintf(fp, "};\n#endif\n");
    fclose(fp);
}

int main(int argc, char **argv)
{
    int a = 1;
    if (argc > 1 && strcmp(argv[1], "--blind") == 0) { sim_blind_feedback = 1; a = 2; }
    const char *out = argc > a ? argv[a] : sim_blind_feedback ? NULL : "velum_policy_weights.h";
    if (getenv("VELUM_SEED")) rng = strtoull(getenv("VELUM_SEED"), NULL, 0);   /* another training seed (ablation repeats) */
    if (sim_blind_feedback) printf("FEEDBACK ABLATION: the network does not see QNX's refusal flag, h or normal\n");
    init_net();
    for (int i = 0; i < 300; i++) { struct sim_task t = random_task(); rollout(SIM_EXPERT, &net, &t, 1, 3); }
    printf("DAgger 0: %ld expert samples, loss %.4f\n", DN, train(15, 3e-3));
    for (int it = 1; it <= 4; it++) {
        for (int i = 0; i < 150; i++) { struct sim_task t = random_task(); rollout(SIM_NET, &net, &t, 1, 3); }
        printf("DAgger %d: %ld samples, loss %.4f\n", it, DN, train(8, 1e-3));
    }
    evaluate("evaluation", 12345u, 200);
    evaluate_maps();
    if (!out) return 0;                                             /* ablation: keep the shipped weights */
    write_weights(out);
    printf("weights written to %s (%d parameters)\n", out, NP);
    return 0;
}
