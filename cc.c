#include "cc.h"

#include <math.h>
#include <string.h>

#define MIN_CWND 4.0
#define CUBIC_C  0.4

static double clamp_cwnd(double v, double max_cwnd) {
    if (v < MIN_CWND) {
        return MIN_CWND;
    }
    if (v > max_cwnd) {
        return max_cwnd;
    }
    return v;
}

static uint64_t clamp_u64(uint64_t v, uint64_t lo, uint64_t hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

int cc_parse_algo(const char *name, CcAlgo *out) {
    if (name == NULL || out == NULL) {
        return -1;
    }
    if (strcmp(name, "reno") == 0 || strcmp(name, "newreno") == 0) {
        *out = CC_RENO;
        return 0;
    }
    if (strcmp(name, "cubic") == 0) {
        *out = CC_CUBIC;
        return 0;
    }
    if (strcmp(name, "bbr") == 0) {
        *out = CC_BBR;
        return 0;
    }
    return -1;
}

const char *cc_algo_name(CcAlgo algo) {
    switch (algo) {
        case CC_RENO:  return "newreno";
        case CC_CUBIC: return "cubic";
        case CC_BBR:   return "bbr";
        default:       return "unknown";
    }
}

void cc_init(CongestionController *cc, CcAlgo algo, uint32_t max_window, uint64_t now_us) {
    memset(cc, 0, sizeof(*cc));
    cc->algo = algo;
    cc->max_cwnd = (double)max_window;
    /* Start at min(max_window, 20) to avoid 5ms startup stall when ACK_EVERY_N=16 */
    cc->cwnd = (cc->max_cwnd < 20.0) ? cc->max_cwnd : 20.0;
    if (cc->cwnd < MIN_CWND) {
        cc->cwnd = MIN_CWND;
    }
    cc->ssthresh = cc->max_cwnd;
    cc->peak_cwnd = cc->cwnd;

    cc->has_rtt = false;
    cc->srtt_us = 20000;
    cc->rttvar_us = 10000;
    cc->min_rtt_us = UINT64_MAX;
    cc->rto_us = 100000;

    cc->bbr_mode = BBR_STARTUP;
    cc->pacing_gain = 2.89;
    cc->bbr_round_start_us = now_us;
    cc->bbr_cycle_stamp_us = now_us;
    cc->bbr_min_rtt_stamp_us = now_us;
}

static void update_bbr(CongestionController *cc, uint32_t newly_acked,
                       uint64_t rtt_us, uint32_t in_flight, uint64_t now_us) {
    static const double probe_gains[8] = {1.25, 0.75, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0};

    /* Track ACK-aggregation burst size (extra_acked) over last 10 ACKs */
    cc->extra_acked_samples[cc->extra_acked_idx] = newly_acked;
    cc->extra_acked_idx = (cc->extra_acked_idx + 1) % 10;
    uint32_t max_burst = 0;
    for (int i = 0; i < 10; i++) {
        if (cc->extra_acked_samples[i] > max_burst) {
            max_burst = cc->extra_acked_samples[i];
        }
    }
    cc->extra_acked = max_burst;

    cc->bbr_delivered_in_round += newly_acked;

    uint64_t round_elapsed = now_us - cc->bbr_round_start_us;
    uint64_t round_target = (cc->min_rtt_us != UINT64_MAX && cc->min_rtt_us > 500)
                                ? cc->min_rtt_us
                                : 500;

    if (round_elapsed >= round_target &&
        cc->bbr_delivered_in_round >= (uint32_t)(cc->cwnd * 0.5)) {
        double sample_bw = ((double)cc->bbr_delivered_in_round * 1e6) / (double)round_elapsed;
        cc->bw_samples[cc->bw_idx] = sample_bw;
        cc->bw_idx = (cc->bw_idx + 1) % 10;

        double max_bw = 0.0;
        for (int i = 0; i < 10; i++) {
            if (cc->bw_samples[i] > max_bw) {
                max_bw = cc->bw_samples[i];
            }
        }
        cc->btl_bw_pps = max_bw;

        cc->bbr_round_start_us = now_us;
        cc->bbr_delivered_in_round = 0;

        if (cc->bbr_mode == BBR_STARTUP) {
            if (cc->btl_bw_pps >= cc->bbr_full_bw * 1.25) {
                cc->bbr_full_bw = cc->btl_bw_pps;
                cc->bbr_full_bw_rounds = 0;
            } else {
                cc->bbr_full_bw_rounds++;
                if (cc->bbr_full_bw_rounds >= 3) {
                    cc->bbr_mode = BBR_DRAIN;
                    cc->pacing_gain = 0.35;
                }
            }
        }
    }

    uint64_t rtt_ref = (cc->min_rtt_us != UINT64_MAX) ? cc->min_rtt_us : rtt_us;
    uint64_t cycle_period = (rtt_ref > round_target) ? rtt_ref : round_target;
    double bdp = (cc->btl_bw_pps * (double)rtt_ref) / 1e6;
    if (bdp < 10.0) {
        bdp = 10.0;
    }

    if (cc->bbr_mode == BBR_DRAIN) {
        if ((double)in_flight <= bdp + (double)cc->extra_acked) {
            cc->bbr_mode = BBR_PROBE_BW;
            cc->bbr_cycle_idx = 0;
            cc->pacing_gain = probe_gains[0];
            cc->bbr_cycle_stamp_us = now_us;
        }
    } else if (cc->bbr_mode == BBR_PROBE_BW) {
        if (now_us - cc->bbr_cycle_stamp_us >= cycle_period) {
            cc->bbr_cycle_idx = (cc->bbr_cycle_idx + 1) % 8;
            cc->pacing_gain = probe_gains[cc->bbr_cycle_idx];
            cc->bbr_cycle_stamp_us = now_us;
        }
        if (now_us - cc->bbr_min_rtt_stamp_us >= 10000000ULL) {
            cc->bbr_mode = BBR_PROBE_RTT;
            cc->pacing_gain = 1.0;
            cc->bbr_probe_rtt_done_us = now_us + 200000ULL;
        }
    } else if (cc->bbr_mode == BBR_PROBE_RTT) {
        if (now_us >= cc->bbr_probe_rtt_done_us) {
            cc->bbr_min_rtt_stamp_us = now_us;
            cc->bbr_mode = BBR_PROBE_BW;
            cc->pacing_gain = probe_gains[cc->bbr_cycle_idx];
            cc->bbr_cycle_stamp_us = now_us;
        }
    }

    if (cc->bbr_mode == BBR_PROBE_RTT) {
        cc->cwnd = MIN_CWND;
    } else if (cc->bbr_mode == BBR_STARTUP) {
        cc->cwnd += (double)newly_acked;
    } else {
        double cwnd_gain = (cc->pacing_gain > 1.0) ? 2.25 : 2.0;
        double target = cwnd_gain * bdp + 2.0 * (double)cc->extra_acked;
        if (target < 20.0) {
            target = 20.0;
        }
        cc->cwnd = target;
    }
}

void cc_on_ack(CongestionController *cc, uint32_t newly_acked,
               uint32_t base_seq, uint64_t rtt_us,
               uint32_t in_flight, uint64_t now_us) {
    if (rtt_us > 0) {
        if (rtt_us < cc->min_rtt_us) {
            cc->min_rtt_us = rtt_us;
            cc->bbr_min_rtt_stamp_us = now_us;
        }
        if (!cc->has_rtt) {
            cc->has_rtt = true;
            cc->srtt_us = rtt_us;
            cc->rttvar_us = rtt_us / 2;
        } else {
            uint64_t abs_err = (cc->srtt_us > rtt_us)
                                   ? (cc->srtt_us - rtt_us)
                                   : (rtt_us - cc->srtt_us);
            cc->rttvar_us = (3 * cc->rttvar_us + abs_err) / 4;
            cc->srtt_us = (7 * cc->srtt_us + rtt_us) / 8;
        }
        uint64_t var_term = (4 * cc->rttvar_us > 1000ULL) ? (4 * cc->rttvar_us) : 1000ULL;
        cc->rto_us = clamp_u64(cc->srtt_us + var_term + 5000ULL, 20000ULL, 1000000ULL);

        cc->rtt_sum_us += rtt_us;
        cc->rtt_samples++;
    }

    if (cc->in_recovery && base_seq >= cc->recovery_end_seq) {
        cc->in_recovery = false;
    }

    if (newly_acked == 0) {
        return;
    }

    /* RFC 5681 / RFC 9438 / RFC 9002: do not grow cwnd during loss recovery */
    if (cc->algo != CC_BBR && cc->in_recovery) {
        return;
    }

    switch (cc->algo) {
        case CC_RENO:
            if (cc->cwnd < cc->ssthresh) {
                cc->cwnd += (double)newly_acked;
            } else {
                cc->cwnd += (double)newly_acked / cc->cwnd;
            }
            break;

        case CC_CUBIC:
            if (cc->cwnd < cc->ssthresh) {
                cc->cwnd += (double)newly_acked;
            } else {
                if (cc->cubic_epoch_start_us == 0) {
                    cc->cubic_epoch_start_us = now_us;
                    if (cc->cubic_w_max <= cc->cwnd) {
                        cc->cubic_w_max = cc->cwnd;
                        cc->cubic_k = 0.0;
                    } else {
                        cc->cubic_k = cbrt((cc->cubic_w_max - cc->cwnd) / CUBIC_C);
                    }
                }
                double srtt_sec = (double)cc->srtt_us / 1e6;
                double t = (double)(now_us - cc->cubic_epoch_start_us) / 1e6;
                double dt = (t + srtt_sec) - cc->cubic_k;
                double w_target = CUBIC_C * dt * dt * dt + cc->cubic_w_max;

                double cubic_inc = 0.0;
                if (w_target > cc->cwnd) {
                    cubic_inc = ((w_target - cc->cwnd) / cc->cwnd) * (double)newly_acked;
                    if (cubic_inc > 0.5 * (double)newly_acked) {
                        cubic_inc = 0.5 * (double)newly_acked;
                    }
                }
                /* RFC 9438 TCP-friendly term: 3*(1-0.7)/(1+0.7) = 0.5294 */
                double reno_inc = (0.5294 * (double)newly_acked) / cc->cwnd;
                cc->cwnd += fmax(cubic_inc, reno_inc);
            }
            break;

        case CC_BBR:
            update_bbr(cc, newly_acked, rtt_us, in_flight, now_us);
            break;
    }

    cc->cwnd = clamp_cwnd(cc->cwnd, cc->max_cwnd);
    if (cc->cwnd > cc->peak_cwnd) {
        cc->peak_cwnd = cc->cwnd;
    }
}

void cc_on_loss(CongestionController *cc, uint32_t next_seq, uint64_t now_us) {
    if (cc->algo == CC_BBR) {
        return;
    }
    if (cc->in_recovery || (now_us - cc->last_loss_us) < cc->srtt_us) {
        return;
    }

    cc->in_recovery = true;
    cc->recovery_end_seq = next_seq;
    cc->last_loss_us = now_us;

    switch (cc->algo) {
        case CC_RENO:
            cc->ssthresh = clamp_cwnd(cc->cwnd * 0.5, cc->max_cwnd);
            cc->cwnd = cc->ssthresh;
            break;

        case CC_CUBIC:
            cc->cubic_w_max = cc->cwnd;
            cc->cwnd = clamp_cwnd(cc->cwnd * 0.7, cc->max_cwnd);
            cc->ssthresh = cc->cwnd;
            cc->cubic_epoch_start_us = 0; /* Starts on first post-recovery ACK */
            break;

        case CC_BBR:
            break;
    }
}

uint64_t cc_pacing_interval_us(const CongestionController *cc) {
    if (cc->srtt_us < 200) {
        return 0;
    }
    if (cc->algo == CC_BBR && cc->btl_bw_pps > 0.0) {
        double rate = cc->pacing_gain * cc->btl_bw_pps;
        if (rate > 1.0) {
            return (uint64_t)(1e6 / rate);
        }
    }
    /* RFC 9002 §7.7: 2.0x in Slow Start, 1.25x in Congestion Avoidance */
    double gain = (cc->cwnd < cc->ssthresh) ? 2.0 : 1.25;
    double denom = cc->cwnd * gain;
    if (denom < 1.0) {
        denom = 1.0;
    }
    return (uint64_t)((double)cc->srtt_us / denom);
}

uint32_t cc_effective_window(const CongestionController *cc) {
    uint32_t w = (uint32_t)cc->cwnd;
    if (w < 4) {
        w = 4;
    }
    if ((double)w > cc->max_cwnd) {
        w = (uint32_t)cc->max_cwnd;
    }
    return w;
}

double cc_avg_rtt_ms(const CongestionController *cc) {
    if (cc->rtt_samples == 0) {
        return (double)cc->srtt_us / 1000.0;
    }
    return ((double)cc->rtt_sum_us / (double)cc->rtt_samples) / 1000.0;
}
