/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The mixer graph: buses, clips, streams and processors in one table and one
 * id space, and the queue of changes that rebuilds it - the one seam between
 * the thread that calls a device and the one that pulls samples out of the
 * master bus. What it allocates on the sound thread comes from the same heap
 * as the rest. */

#include "fluxion_audio_internal.h"

static void lock(au_graph *graph) {
    while (atomic_exchange_explicit(&graph->lock, true, memory_order_acquire)) {
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#endif
    }
}

static void unlock(au_graph *graph) { atomic_store_explicit(&graph->lock, false, memory_order_release); }

static void destroy_object(au_object object) {
    switch (object.kind) {
    case AU_BUS_OBJECT: au_bus_destroy(object.ptr); break;
    case AU_DATA_OBJECT: au_data_destroy(object.ptr); break;
    case AU_STREAM_OBJECT: au_stream_destroy(object.ptr); break;
    case AU_PROCESSOR_OBJECT: au_processor_destroy(object.ptr); break;
    }
}

/* What a change carries, let go of when it never reaches the table. */
static void drop_command(const au_command *command) {
    switch (command->op) {
    case AU_INIT_DATA: au_data_destroy(command->ptr); break;
    case AU_INIT_STREAM: au_voice_state_release(command->ptr); break;
    case AU_INIT_PROCESSOR: au_processor_destroy(command->ptr); break;
    }
}

/* ---- The calling thread ----------------------------------------------------- */

/* An id let go of, smallest first, or the next. */
AU_FN au_id au_graph_next_id(au_graph *graph) {
    au_id *heap = graph->free_ids.items;
    size_t n = graph->free_ids.len;
    if (n == 0) return ++graph->last_id;
    au_id least = heap[0], last = heap[--n];
    size_t at = 0;
    for (size_t child; (child = 2 * at + 1) < n; at = child) {
        if (child + 1 < n && heap[child + 1] < heap[child]) child++;
        if (heap[child] >= last) break;
        heap[at] = heap[child];
    }
    heap[at] = last;
    graph->free_ids.len = n;
    return least;
}

AU_FN bool au_graph_submit(au_graph *graph, au_command command) {
    lock(graph);
    bool room = AU_RESERVE(&graph->pending, graph->pending.len + 1);
    if (room) graph->pending.items[graph->pending.len++] = command;
    unlock(graph);
    if (!room) drop_command(&command);
    return room;
}

AU_FN void au_graph_delete(au_graph *graph, au_id id) {
    au_graph_submit(graph, (au_command){ .op = AU_DELETE, .id = id });
    if (!AU_RESERVE(&graph->free_ids, graph->free_ids.len + 1)) return;
    au_id *heap = graph->free_ids.items;
    size_t at = graph->free_ids.len++;
    for (; at > 0 && heap[(at - 1) / 2] > id; at = (at - 1) / 2) heap[at] = heap[(at - 1) / 2];
    heap[at] = id;
}

/* ---- The sound thread ------------------------------------------------------- */

/* Object `id` when it is a `kind`. */
static void *object_of(au_graph *graph, uint32_t kind, au_id id) {
    if (id == 0 || id > graph->objects.len) return NULL;
    au_object object = graph->objects.items[id - 1];
    return object.kind == kind ? object.ptr : NULL;
}

/* `object` at `id`, in place of anything there before. */
static void put_object(au_graph *graph, au_id id, au_object object) {
    if (id > graph->objects.len) {
        if (!AU_RESERVE(&graph->objects, id)) {
            destroy_object(object);
            return;
        }
        memset(graph->objects.items + graph->objects.len, 0, (id - graph->objects.len) * sizeof(au_object));
        graph->objects.len = id;
    }
    destroy_object(graph->objects.items[id - 1]);
    graph->objects.items[id - 1] = object;
}

static void apply(au_graph *graph, au_commands *commands) {
    for (size_t i = 0; i < commands->len; i++) {
        const au_command *c = &commands->items[i];
        au_bus *bus;
        au_stream *stream;
        au_processor *processor;
        switch (c->op) {
        case AU_DELETE:
            if (c->id == 0 || c->id > graph->objects.len) break;
            au_object object = graph->objects.items[c->id - 1];
            graph->objects.items[c->id - 1] = (au_object){ 0 };
            if (object.kind == AU_BUS_OBJECT && graph->master == object.ptr) graph->master = NULL;
            destroy_object(object);
            break;
        case AU_INIT_BUS:
            if ((bus = au_bus_create())) put_object(graph, c->id, (au_object){ AU_BUS_OBJECT, bus });
            break;
        case AU_SET_BUS_OUTPUT:
            if ((bus = object_of(graph, AU_BUS_OBJECT, c->id))) au_bus_set_output(bus, object_of(graph, AU_BUS_OBJECT, c->other));
            break;
        case AU_SET_MASTER_BUS: graph->master = object_of(graph, AU_BUS_OBJECT, c->id); break;
        case AU_ADD_PROCESSOR:
            if ((bus = object_of(graph, AU_BUS_OBJECT, c->id)) && (processor = object_of(graph, AU_PROCESSOR_OBJECT, c->other)))
                au_bus_add_processor(bus, processor);
            break;
        case AU_REMOVE_PROCESSOR:
            if ((bus = object_of(graph, AU_BUS_OBJECT, c->id)) && (processor = object_of(graph, AU_PROCESSOR_OBJECT, c->other)))
                au_bus_remove_processor(bus, processor);
            break;
        case AU_INIT_DATA: put_object(graph, c->id, (au_object){ AU_DATA_OBJECT, c->ptr }); break;
        case AU_INIT_STREAM: {
            /* The stream takes the change's hold on its state. */
            au_data *data = object_of(graph, AU_DATA_OBJECT, c->other);
            if (data && (stream = au_stream_create(data, c->ptr))) put_object(graph, c->id, (au_object){ AU_STREAM_OBJECT, stream });
            else au_voice_state_release(c->ptr);
            break;
        }
        case AU_PLAY_STREAM:
            if ((stream = object_of(graph, AU_STREAM_OBJECT, c->id))) au_stream_play(stream);
            break;
        case AU_STOP_STREAM:
            if ((stream = object_of(graph, AU_STREAM_OBJECT, c->id))) au_stream_stop(stream, c->flag);
            break;
        case AU_SET_STREAM_OUTPUT:
            if ((stream = object_of(graph, AU_STREAM_OBJECT, c->id))) au_stream_set_output(stream, object_of(graph, AU_BUS_OBJECT, c->other));
            break;
        case AU_SEEK_STREAM:
            if ((stream = object_of(graph, AU_STREAM_OBJECT, c->id))) au_stream_seek(stream, c->frame);
            break;
        case AU_SET_STREAM_LOOPING:
            if ((stream = object_of(graph, AU_STREAM_OBJECT, c->id))) stream->looping = c->flag;
            break;
        case AU_SET_STREAM_SPEED:
            if ((stream = object_of(graph, AU_STREAM_OBJECT, c->id))) au_stream_set_speed(stream, c->value);
            break;
        case AU_INIT_PROCESSOR: put_object(graph, c->id, (au_object){ AU_PROCESSOR_OBJECT, c->ptr }); break;
        case AU_SET_GAIN:
        case AU_SET_PAN:
        case AU_SET_PITCH:
            if (!(processor = object_of(graph, AU_PROCESSOR_OBJECT, c->id))) break;
            if (processor->kind != c->op - AU_SET_GAIN) break;
            if (processor->kind == AU_PITCH) processor->pitch.pitch = c->value;
            else processor->value = c->value;
            break;
        }
    }
    commands->len = 0;
}

/* Every object, and what was queued and never applied: the sound thread has
 * stopped. */
AU_FN void au_graph_deinit(au_graph *graph) {
    apply(graph, &graph->pending);
    for (size_t i = 0; i < graph->objects.len; i++) destroy_object(graph->objects.items[i]);
    free(graph->objects.items);
    free(graph->free_ids.items);
    free(graph->pending.items);
    free(graph->working.items);
    free(graph->mixed.items);
}

AU_FN void au_graph_get_samples(au_graph *graph, uint32_t frames, uint32_t channels, uint32_t sample_rate, float *out) {
    lock(graph);
    au_commands swap = graph->pending;
    graph->pending = graph->working;
    graph->working = swap;
    unlock(graph);
    apply(graph, &graph->working);

    const size_t wanted = (size_t)frames * channels;
    if (!graph->master || !au_bus_generate(graph->master, frames, channels, sample_rate, &graph->mixed)) {
        memset(out, 0, wanted * sizeof(float));
        return;
    }
    const float *mixed = graph->mixed.items;
    for (size_t i = 0; i < wanted; i++) out[i] = au_maxf(-1, au_minf(mixed[i], 1));
}
