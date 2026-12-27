/* Preserve comment bytes while applying the structural printer's layout. */
#include "trivia.h"
#include "lexer.h"

#include <stdlib.h>

static bool newline(const char *s, size_t begin, size_t end)
{
    return begin < end && memchr(s + begin, '\n', end - begin);
}

void nmf_trivia_collect(nmf_ast_t *ast, nmf_arena_t *arena)
{
    nmf_lexer_t lex;
    nmf_lexer_start_trivia(&lex, ast->source);
    nmf_trivia_t **tail = &ast->trivia, *pending = NULL, *last = NULL;
    size_t end = 0;
    const char *text = ast->source.text;
    for (;;) {
        bool break_before = newline(text, end, lex.span.begin);
        if (last)
            last->newline_after |= break_before;
        if (lex.kind == NMF_TOKEN_LINE_COMMENT || lex.kind == NMF_TOKEN_BLOCK_COMMENT) {
            nmf_trivia_t *comment = nmf_arena_alloc(arena, sizeof(*comment));
            if (!comment)
                return;
            comment->span = lex.span;
            comment->newline_before = break_before;
            comment->newline_after = lex.kind == NMF_TOKEN_LINE_COMMENT;
            *tail = comment;
            tail = &comment->next;
            last = comment;
            if (!pending)
                pending = comment;
        } else {
            for (; pending; pending = pending->next)
                pending->before = lex.span.begin;
            if (lex.kind == NMF_TOKEN_END)
                return;
            last = NULL;
        }
        end = lex.span.end;
        nmf_lexer_next(&lex);
    }
}

static bool mark(nmf_trivia_offsets_t *list, size_t at)
{
    if (list->count == list->capacity) {
        if (list->capacity > SIZE_MAX / sizeof(*list->data) / 2)
            return false;
        size_t capacity = list->capacity ? list->capacity * 2 : 16;
        size_t *data = realloc(list->data, capacity * sizeof(*data));
        if (!data)
            return false;
        list->data = data;
        list->capacity = capacity;
    }
    list->data[list->count++] = at;
    return true;
}

void nmf_trivia_omit(nmf_trivia_layout_t *layout, size_t at)
{
    if (layout && !layout->failed)
        layout->failed = !mark(&layout->omitted, at);
}

void nmf_trivia_add(nmf_trivia_layout_t *layout, size_t at)
{
    if (layout && !layout->failed)
        layout->failed = !mark(&layout->added, at);
}

void nmf_trivia_reverse_slot(nmf_trivia_layout_t *layout, size_t at)
{
    if (!layout->failed)
        layout->failed = !mark(&layout->reversed_slots, at);
}

static int offset_order(const void *a, const void *b)
{
    size_t x = *(const size_t *)a, y = *(const size_t *)b;
    return (x > y) - (x < y);
}

/* These compounds print without interior whitespace. Give them just one
 * boundary so a comment cannot split a connection arrow or tagged literal. */
static void join_glued(nmf_lexer_t *lex)
{
    enum { GLUED_ARROW = NMF_TOKEN_BLOCK_COMMENT + 1 };
    bool arrow = lex->kind == '-';
    if (!arrow && !nmf_lexer_is(lex, "bytes") && !nmf_lexer_is(lex, "guid"))
        return;
    nmf_lexer_t next = *lex;
    nmf_lexer_next(&next);
    if (arrow ? next.kind == '>'
              : next.kind == NMF_TOKEN_STRING && next.span.begin == lex->span.end) {
        lex->span.end = lex->cursor = next.span.end;
        if (arrow)
            lex->kind = GLUED_ARROW;
    }
}

static void advance(nmf_lexer_t *lex)
{
    nmf_lexer_next(lex);
    join_glued(lex);
}

static bool at_edit(const nmf_lexer_t *lex, const nmf_trivia_offsets_t *list, size_t *index)
{
    while (*index < list->count && list->data[*index] < lex->span.begin)
        ++*index;
    return *index < list->count && list->data[*index] == lex->span.begin;
}

static bool closing(int token)
{
    return token == ')' || token == ']' || token == '}';
}

static bool word_or_string(int token)
{
    return token == NMF_TOKEN_IDENTIFIER || token == NMF_TOKEN_STRING;
}

/* A ref type can end in `>=` in the source; the printer separates it. */
static void type_assignment(nmf_lexer_t *printed)
{
    nmf_lexer_t eq = *printed;
    nmf_lexer_next(&eq);
    if (eq.kind == '=') {
        printed->kind = NMF_TOKEN_GREATER_EQUAL;
        printed->span.end = printed->cursor = eq.span.end;
    }
}

static void indent(nmf_buffer_t *out, size_t amount)
{
    for (size_t i = 0; i < amount; i++)
        nmf_append(out, " ", 1);
}

/* Canonical gaps contain only whitespace; cache the indent of this line. */
static size_t indentation(const char *text, size_t left, size_t right, size_t spaces)
{
    for (size_t i = right; i > left; i--)
        if (text[i - 1] == '\n')
            return right - i;
    return spaces;
}

static bool line_start(const nmf_buffer_t *out)
{
    return !out->size || out->data[out->size - 1] == '\n';
}

/* Render one occupied gap. Always keep the original comment bytes. The
 * canonical indentation belongs to the next token, or the inside of a
 * body for a comment immediately before its closing brace. */
static void gap(nmf_buffer_t *out, const char *source, const nmf_trivia_t *first,
                const nmf_trivia_t *after, const char *text, size_t left, size_t right, int next,
                size_t spaces)
{
    size_t comment_spaces = spaces;
    bool multiline = newline(text, left, right);
    if (multiline && next == '}')
        comment_spaces += 4;
    for (const nmf_trivia_t *c = first; c != after; c = c->next) {
        if (c->newline_before && !line_start(out))
            nmf_append(out, "\n", 1);
        if (line_start(out))
            indent(out, comment_spaces);
        else
            nmf_append(out, " ", 1);
        nmf_append(out, source + c->span.begin, c->span.end - c->span.begin);
        if (c->newline_after)
            nmf_append(out, "\n", 1);
    }
    if (line_start(out)) {
        if (multiline) {
            const char *nl = memchr(text + left, '\n', right - left);
            nmf_append(out, nl + 1, (size_t)((text + right) - (nl + 1)));
        } else if (next != NMF_TOKEN_END)
            indent(out, spaces);
    } else if (right != left)
        nmf_append(out, text + left, right - left);
    else if (next != NMF_TOKEN_END)
        nmf_append(out, " ", 1);
    else
        nmf_append(out, "\n", 1);
}

/* The two legal fields have scalar values. Use lexer boundaries, never
 * punctuation in the label or its comments, to move each complete field. */
static void state_first(nmf_buffer_t *out, size_t start, size_t comma)
{
    size_t second = comma + 1, end = out->size - 1;
    if (out->data[second] == ' ' && out->data[second + 1] != '/')
        second++;
    nmf_buffer_t fields = {0};
    nmf_append(&fields, out->data + second, end - second);
    nmf_append(&fields, ",", 1);
    if (out->data[start] != ' ' && out->data[start] != '\n')
        nmf_append(&fields, " ", 1);
    nmf_append(&fields, out->data + start, comma - start);
    out->size = start;
    if (fields.failed)
        out->failed = true;
    else {
        nmf_append(out, fields.data, fields.size);
        nmf_append(out, "]", 1);
    }
    free(fields.data);
}

void nmf_trivia_write(const nmf_ast_t *ast, nmf_trivia_layout_t *layout, nmf_buffer_t *text)
{
    if (text->failed || layout->failed) {
        text->failed = true;
        return;
    }
    const nmf_trivia_offsets_t *omitted = &layout->omitted, *added = &layout->added;
    if (omitted->count)
        qsort(omitted->data, omitted->count, sizeof(*omitted->data), offset_order);
    nmf_lexer_t source, printed;
    nmf_lexer_start(&source, ast->source);
    join_glued(&source);
    nmf_lexer_start(&printed, (nmf_source_t){NULL, text->data, text->size});
    join_glued(&printed);
    nmf_buffer_t out = {0};
    const nmf_trivia_t *comment = ast->trivia;
    size_t copied = 0, spaces = 0, old_edit = 0, new_edit = 0;
    size_t slot = 0, start = 0, comma = 0;
    /* Walk corresponding tokens, projecting out only known syntactic edits.
     * A comment on an omitted token follows the next surviving boundary. */
    while ((comment || slot < layout->reversed_slots.count) && !out.failed) {
        int a = source.kind, b = printed.kind;
        if (at_edit(&source, omitted, &old_edit) || (a == ',' && closing(b))) {
            advance(&source);
            continue;
        }
        bool inserted = at_edit(&printed, added, &new_edit) || (b == ',' && closing(a));
        size_t right = printed.span.begin;
        spaces = indentation(text->data, copied, right, spaces);
        if (!inserted) {
            if (a == NMF_TOKEN_GREATER_EQUAL && b == '>') {
                type_assignment(&printed);
                b = printed.kind;
            }
            if (a != b && !(word_or_string(a) && word_or_string(b))) {
                /* An unrecognized spelling rewrite must not guess at a
                 * comment's destination. Preserve the original source. */
                free(out.data);
                out = (nmf_buffer_t){0};
                nmf_append(&out, ast->source.text, ast->source.size);
                copied = text->size;
                break;
            }
            const nmf_trivia_t *first = comment;
            while (comment && (b == NMF_TOKEN_END || comment->before < source.span.end))
                comment = comment->next;
            if (first != comment) {
                gap(&out, ast->source.text, first, comment, text->data, copied, right, b, spaces);
                copied = right;
            }
            if (a != NMF_TOKEN_END)
                advance(&source);
        }
        size_t end = printed.span.end;
        nmf_append(&out, text->data + copied, end - copied);
        copied = end;
        if (!out.failed && slot < layout->reversed_slots.count) {
            if (b == '[' && right == layout->reversed_slots.data[slot])
                start = out.size;
            else if (start && b == ',')
                comma = out.size - 1;
            else if (start && comma && b == ']') {
                state_first(&out, start, comma);
                start = comma = 0;
                slot++;
            }
        }
        if (b == NMF_TOKEN_END)
            break;
        advance(&printed);
    }
    nmf_append(&out, text->data + copied, text->size - copied);
    if (out.failed) {
        free(out.data);
        text->failed = true;
    } else {
        free(text->data);
        *text = out;
    }
}
