#include "midi_out.h"
#include <alsa/asoundlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct MidiOut {
    snd_seq_t *seq;
    int        port;
};

/* A software synth's input port: one taking subscriptions that says it is
 * a synthesizer (FluidSynth, TiMidity) or plays General MIDI.  Hardware
 * MIDI interfaces (and Midi Through) don't count: nothing says something
 * is plugged into them - those are connected by hand. */
static bool is_soft_synth(const snd_seq_port_info_t *pi) {
    unsigned cap  = snd_seq_port_info_get_capability(pi);
    unsigned type = snd_seq_port_info_get_type(pi);
    unsigned want = SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE;
    return (cap & want) == want && !(type & SND_SEQ_PORT_TYPE_HARDWARE) &&
           (type & (SND_SEQ_PORT_TYPE_SYNTH | SND_SEQ_PORT_TYPE_SYNTHESIZER |
                    SND_SEQ_PORT_TYPE_MIDI_GM));
}

/* Connects the port to the first software synth running (its name into
 * name); false when there is none. */
static bool connect_synth(MidiOut *m, char *name, size_t len) {
    snd_seq_client_info_t *ci;
    snd_seq_port_info_t   *pi;
    snd_seq_client_info_alloca(&ci);
    snd_seq_port_info_alloca(&pi);
    int self = snd_seq_client_id(m->seq);
    snd_seq_client_info_set_client(ci, -1);
    while (snd_seq_query_next_client(m->seq, ci) >= 0) {
        int c = snd_seq_client_info_get_client(ci);
        if (c == self) continue;
        snd_seq_port_info_set_client(pi, c);
        snd_seq_port_info_set_port(pi, -1);
        while (snd_seq_query_next_port(m->seq, pi) >= 0) {
            if (!is_soft_synth(pi)) continue;
            int p = snd_seq_port_info_get_port(pi);
            if (snd_seq_connect_to(m->seq, m->port, c, p) < 0) continue;
            snprintf(name, len, "%s (%d:%d)", snd_seq_client_info_get_name(ci), c, p);
            return true;
        }
    }
    return false;
}

MidiOut *midi_out_open(void) {
    MidiOut *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    if (snd_seq_open(&m->seq, "default", SND_SEQ_OPEN_OUTPUT, 0) < 0) {
        fprintf(stderr, "midi: snd_seq_open failed\n");
        free(m); return NULL;
    }
    snd_seq_set_client_name(m->seq, "gemu-mos NES 2A03");
    m->port = snd_seq_create_simple_port(m->seq, "2A03",
        SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (m->port < 0) {
        fprintf(stderr, "midi: port creation failed\n");
        snd_seq_close(m->seq); free(m); return NULL;
    }
    char synth[128];
    if (connect_synth(m, synth, sizeof synth))
        fprintf(stderr, "midi: ALSA %d:0 playing through %s\n", snd_seq_client_id(m->seq), synth);
    else
        fprintf(stderr, "midi: ALSA %d:0 ready - connect a synth with:  aconnect %d:0 <synth:port>\n",
                snd_seq_client_id(m->seq), snd_seq_client_id(m->seq));
    return m;
}

/* The port's subscribers, PipeWire's bridge aside: it takes every port
 * there is into its graph, whether anything plays it there or not. */
bool midi_out_listened(MidiOut *m) {
    if (!m) return false;
    snd_seq_query_subscribe_t *q;
    snd_seq_client_info_t *ci;
    snd_seq_query_subscribe_alloca(&q);
    snd_seq_client_info_alloca(&ci);
    snd_seq_addr_t root = { .client = (unsigned char)snd_seq_client_id(m->seq),
                            .port = (unsigned char)m->port };
    snd_seq_query_subscribe_set_root(q, &root);
    snd_seq_query_subscribe_set_type(q, SND_SEQ_QUERY_SUBS_READ);
    for (int i = 0;; i++) {
        snd_seq_query_subscribe_set_index(q, i);
        if (snd_seq_query_port_subscribers(m->seq, q) < 0) return false;
        const snd_seq_addr_t *to = snd_seq_query_subscribe_get_addr(q);
        if (snd_seq_get_any_client_info(m->seq, to->client, ci) >= 0 &&
            strncmp(snd_seq_client_info_get_name(ci), "PipeWire", 8) == 0)
            continue;
        return true;
    }
}

void midi_out_close(MidiOut *m) {
    if (!m) return;
    snd_seq_close(m->seq);
    free(m);
}

static void send_ev(MidiOut *m, snd_seq_event_t *ev) {
    snd_seq_ev_set_subs(ev);
    snd_seq_ev_set_direct(ev);
    snd_seq_ev_set_source(ev, m->port);
    snd_seq_event_output_direct(m->seq, ev);
}

void midi_out_note_on(MidiOut *m, int ch, int note, int vel) {
    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    snd_seq_ev_set_noteon(&ev, ch, note, vel);
    send_ev(m, &ev);
}

void midi_out_note_off(MidiOut *m, int ch, int note) {
    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    snd_seq_ev_set_noteoff(&ev, ch, note, 0);
    send_ev(m, &ev);
}

void midi_out_program(MidiOut *m, int ch, int prog) {
    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    snd_seq_ev_set_pgmchange(&ev, ch, prog);
    send_ev(m, &ev);
}

void midi_out_cc(MidiOut *m, int ch, int cc, int val) {
    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    snd_seq_ev_set_controller(&ev, ch, cc, val);
    send_ev(m, &ev);
}

void midi_out_bend(MidiOut *m, int ch, int bend) {
    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    snd_seq_ev_set_pitchbend(&ev, ch, bend);
    send_ev(m, &ev);
}

void midi_out_all_off(MidiOut *m) {
    for (int ch = 0; ch < 16; ch++) {
        snd_seq_event_t ev;
        snd_seq_ev_clear(&ev);
        snd_seq_ev_set_controller(&ev, ch, 123, 0);
        send_ev(m, &ev);
    }
}
