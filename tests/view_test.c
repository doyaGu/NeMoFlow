/* The view writes nodes in the shape of the statements they act as. */
#include "../src/decompile/view.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SCRIPT, OP, SWITCH, SELECT, PASS, IF, WAIT, LOOP, SHOW, COUNT };

static const char *const start[] = {"Start"}, *const done[] = {"Done"};
static const char *const in[] = {"In"}, *const out[] = {"Out"};
static const char *const two_in[] = {"In 0", "In 1"}, *const branches[] = {"True", "False"};
static const char *const cases[] = {"None", "Out 1", "Out 2"}, *const case_labels[] = {NULL, "1", "2"};
static const char *const choices[] = {"A", "B"};
static const char *const loop_in[] = {"In", "Loop In"}, *const loop_out[] = {"Out", "Loop Out"};
static const nmf_view_slot_t item[] = {{"target", "Item"}};

static const nmf_view_node_t nodes[COUNT] = {
    [SCRIPT] = {.name = "Forms", .parent = NMF_VIEW_NONE, .inputs = start, .input_count = 1, .outputs = done,
                .output_count = 1},
    [OP] = {.name = "Op#1", .block = "Op[Addition]", .inputs = in, .input_count = 1, .outputs = out,
            .output_count = 1, .form = NMF_VIEW_ASSIGN, .target = "Sum", .expression = "Left + Right"},
    [SWITCH] = {.name = "Switch On Parameter", .block = "Switch On Parameter", .inputs = in, .input_count = 1,
                .outputs = cases, .output_count = 3, .form = NMF_VIEW_SWITCH, .expression = "Mode",
                .labels = case_labels},
    [SELECT] = {.name = "Parameter Selector", .block = "Parameter Selector", .inputs = two_in, .input_count = 2,
                .outputs = out, .output_count = 1, .form = NMF_VIEW_SELECT, .target = "Pick", .labels = choices},
    [PASS] = {.name = "Nop", .block = "Nop", .inputs = in, .input_count = 1, .outputs = out, .output_count = 1,
              .form = NMF_VIEW_PASS},
    [IF] = {.name = "If", .block = "Test", .inputs = in, .input_count = 1, .outputs = branches, .output_count = 2,
            .form = NMF_VIEW_IF, .expression = "Pick == A"},
    [WAIT] = {.name = "Delayer", .block = "Delayer", .inputs = in, .input_count = 1, .outputs = out,
              .output_count = 1, .form = NMF_VIEW_WAIT, .expression = "100 ms"},
    [LOOP] = {.name = "Group Iterator", .block = "Group Iterator", .inputs = loop_in, .input_count = 2,
              .outputs = loop_out, .output_count = 2, .form = NMF_VIEW_LOOP, .expression = "each Item in Items",
              .body = 1, .again = 1},
    [SHOW] = {.name = "Show", .block = "Show", .inputs = in, .input_count = 1, .outputs = out, .output_count = 1,
              .reads = item, .read_count = 1},
};

static const nmf_view_link_t links[] = {
    {SCRIPT, SCRIPT, OP, 0, 0, 0},
    {SCRIPT, OP, SWITCH, 0, 0, 0},
    {SCRIPT, SWITCH, SELECT, 1, 0, 0},
    {SCRIPT, SWITCH, SELECT, 2, 1, 0},
    {SCRIPT, SWITCH, SCRIPT, 0, 0, 0},
    {SCRIPT, SELECT, PASS, 0, 0, 1},
    {SCRIPT, PASS, IF, 0, 0, 1},
    {SCRIPT, IF, WAIT, 0, 0, 0},
    {SCRIPT, IF, SCRIPT, 1, 0, 0},
    {SCRIPT, WAIT, LOOP, 0, 0, 0},
    {SCRIPT, LOOP, SHOW, 1, 0, 0},
    {SCRIPT, SHOW, LOOP, 0, 1, 0},
    {SCRIPT, LOOP, SCRIPT, 0, 0, 0},
};

static const char expected[] =
    "// Forms, for reading: this is not NMF source and does not compile.\n"
    "\n"
    "script Forms (in Start; out Done)\n"
    "  on Start:\n"
    "    Sum = Left + Right\n"
    "    switch Mode:\n"
    "      case 1:\n"
    "        Pick = A\n"
    "        after 2 frames: if Pick == A:  // If\n"
    "          wait 100 ms\n"
    "          for each Item in Items:\n"
    "            Show(target: Item)\n"
    "            next\n"
    "          emit Done\n"
    "        else:\n"
    "          emit Done\n"
    "      case 2:\n"
    "        Pick = B\n"
    "        after 2 frames: goto If\n"
    "      default:\n"
    "        emit Done\n";

static void test_sequencer_forms(void)
{
    /* Sequencer entered on Reset (clear) BEFORE In must print `reset Seq`
     * without prematurely showing Seq, and then render `switch next step of Seq:`
     * on In without emitting a fake `default:` arm for the quiet output. */
    static const char *const root_in[] = {"ResetFirst", "Run"}, *const root_out[] = {"Done"};
    static const char *const seq_in[] = {"In", "Reset"}, *const seq_out[] = {"Exit Reset", "Out 1"};
    static const char *const seq_labels[] = {NULL, "1"};
    enum { S_ROOT, S_SEQ, S_COUNT };
    const nmf_view_node_t seq_nodes[S_COUNT] = {
        [S_ROOT] = {.name = "SeqScript", .parent = NMF_VIEW_NONE, .inputs = root_in, .input_count = 2,
                    .outputs = root_out, .output_count = 1},
        [S_SEQ] = {.name = "Seq", .block = "Sequencer", .inputs = seq_in, .input_count = 2,
                   .outputs = seq_out, .output_count = 2, .form = NMF_VIEW_SWITCH, .on = 0,
                   .expression = "next step of Seq", .labels = seq_labels, .steps = true,
                   .clear = 2, .quiet = 1},
    };
    const nmf_view_link_t seq_links[] = {
        {S_ROOT, S_ROOT, S_SEQ, 0, 1, 0},   /* ResetFirst -> Seq.Reset */
        {S_ROOT, S_ROOT, S_SEQ, 1, 0, 0},   /* Run -> Seq.In */
        {S_ROOT, S_SEQ, S_ROOT, 0, 0, 0},   /* Seq.Exit Reset (quiet!) -> Done */
        {S_ROOT, S_SEQ, S_ROOT, 1, 0, 0},   /* Seq.Out 1 -> Done */
    };
    const nmf_view_t view = {.title = "Seq", .nodes = seq_nodes, .node_count = S_COUNT,
                             .links = seq_links, .link_count = sizeof(seq_links) / sizeof(*seq_links)};
    nmf_buffer_t text = {0};
    if (!nmf_view_print(&view, &text)) {
        fputs("view sequencer clear: not printed\n", stderr);
        exit(1);
    }
    nmf_append(&text, "", 1);
    if (text.failed || !strstr(text.data, "on ResetFirst:\n    reset Seq\n") ||
        !strstr(text.data, "on Run:\n    switch next step of Seq:  // Seq\n      case 1:\n        emit Done\n") ||
        strstr(text.data, "default:")) {
        fprintf(stderr, "view sequencer clear unexpected:\n%s\n", text.data ? text.data : "");
        free(text.data);
        exit(1);
    }
    free(text.data);

    /* Sequencer entered on restart with expression == NULL must still render `steps:`. */
    const nmf_view_node_t step_nodes[S_COUNT] = {
        [S_ROOT] = {.name = "StepsScript", .parent = NMF_VIEW_NONE, .inputs = start, .input_count = 1,
                    .outputs = done, .output_count = 1},
        [S_SEQ] = {.name = "Seq", .block = "Sequencer", .inputs = seq_in, .input_count = 2,
                   .outputs = seq_out, .output_count = 2, .form = NMF_VIEW_SWITCH, .on = 0,
                   .expression = NULL, .labels = seq_labels, .steps = true, .restart = 2, .quiet = 1},
    };
    const nmf_view_link_t step_links[] = {
        {S_ROOT, S_ROOT, S_SEQ, 0, 1, 0},   /* Start -> Seq.Reset (restart) */
        {S_ROOT, S_SEQ, S_ROOT, 1, 0, 0},   /* Seq.Out 1 -> Done */
    };
    const nmf_view_t step_view = {.title = "Steps", .nodes = step_nodes, .node_count = S_COUNT,
                                  .links = step_links, .link_count = sizeof(step_links) / sizeof(*step_links)};
    text = (nmf_buffer_t){0};
    if (!nmf_view_print(&step_view, &text)) {
        fputs("view sequencer steps: not printed\n", stderr);
        exit(1);
    }
    nmf_append(&text, "", 1);
    if (text.failed || !strstr(text.data, "steps:\n      step 1:\n        emit Done\n")) {
        fprintf(stderr, "view sequencer steps unexpected:\n%s\n", text.data ? text.data : "");
        free(text.data);
        exit(1);
    }
    free(text.data);
}

int main(void)
{
    nmf_view_t view = {.title = "Forms", .nodes = nodes, .node_count = COUNT, .links = links,
                       .link_count = sizeof(links) / sizeof(*links)};
    nmf_buffer_t text = {0};
    if (!nmf_view_print(&view, &text)) {
        fputs("view: not printed\n", stderr);
        return 1;
    }
    nmf_append(&text, "", 1);
    bool same = !text.failed && !strcmp(text.data, expected);
    if (!same)
        fprintf(stderr, "view: expected\n%s\ngot\n%s\n", expected, text.data ? text.data : "");
    free(text.data);
    if (!same)
        return 1;
    test_sequencer_forms();
    puts("view forms: ok");
    return 0;
}
