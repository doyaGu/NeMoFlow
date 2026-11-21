#ifndef NMF_SYNTHESIS_LEVELS_H
#define NMF_SYNTHESIS_LEVELS_H

/* What the graph of a behavior may be made of is numbered: each level allows
 * what the ones before it do and something more. Whoever keeps graphs
 * records the level they were made at; the numbers are those a region ledger
 * writes. */
enum {
    NMF_NATIVE_RTL_LEDGER = 28,       /* storage, tests and pulses */
    NMF_NATIVE_QUEUED_LEDGER = 29,    /* timers of no frames */
    NMF_NATIVE_FRAME_LEDGER = 30,     /* frame handlers and frame timers */
    NMF_NATIVE_TIME_LEDGER = 31,      /* engine time */
    NMF_NATIVE_RECEPTION_LEDGER = 32, /* messages */
    NMF_NATIVE_FSM_LEDGER = 33,       /* state machines */
    NMF_NATIVE_EDGE_LEDGER = 34,      /* edges of signals */
    NMF_NATIVE_ANY_LEDGER = 35        /* unions of pulses */
};

#endif
