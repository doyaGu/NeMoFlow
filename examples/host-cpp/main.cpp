// A host written in C++: a catalog that knows one prototype, no objects of
// its own, and a builder that writes down what it is asked to make. A script
// is built in it; the behaviors of a second source, if one is given, are run
// for reference. Only the public headers are used.
#include <nmf/build.h>
#include <nmf/core.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

// ---- The catalog -----------------------------------------------------------

struct Slot {
    nmf_slot_kind_t kind;
    const char *name;
};

// The building block every relay is made of: one pulse in, one pulse out.
const nmf_guid_t nop_guid = {0x302561c4, 0x0d282980};
const Slot nop_slots[] = {{NMF_SLOT_PULSE_IN, "In"}, {NMF_SLOT_PULSE_OUT, "Out"}};

nmf_entry_t find(void *, const char *name)
{
    return std::strcmp(name, "Nop") == 0 ? 1 : 0;
}

// An extern block names the prototype it declares by its guid.
nmf_entry_t lookup(void *, nmf_guid_t guid)
{
    return guid.d1 == nop_guid.d1 && guid.d2 == nop_guid.d2 ? 1 : 0;
}

int describe(void *, nmf_entry_t entry, nmf_prototype_info_t *out)
{
    if (entry != 1)
        return 1;
    *out = nmf_prototype_info_t{};
    out->guid = nop_guid;
    out->name = "Nop";
    out->version = 65536;
    for (const Slot &slot : nop_slots)
        out->slots[slot.kind]++;
    return 0;
}

int slot(void *, nmf_entry_t entry, nmf_slot_kind_t kind, size_t index, nmf_slot_info_t *out)
{
    for (const Slot &slot : nop_slots)
        if (entry == 1 && slot.kind == kind && index-- == 0) {
            *out = nmf_slot_info_t{};
            out->name = slot.name;
            return 0;
        }
    return 1;
}

// The language's own words (int, bool, float, str, time) need no help from
// the catalog; a host lists the other parameter types it has here.
bool type(void *, const char *, nmf_guid_t *)
{
    return false;
}

const char *type_name(void *, nmf_guid_t)
{
    return nullptr;
}

bool class_type(void *, int, nmf_guid_t *)
{
    return false;
}

bool describe_type(void *, nmf_guid_t type, nmf_type_info_t *out)
{
    const nmf_guid_t integer = {0x5a5716fd, 0x44e276d7};
    if (type.d1 != integer.d1 || type.d2 != integer.d2)
        return false;
    *out = nmf_type_info_t{};
    out->size = 4; // an Integer: one word, kept as it is

    return true;
}

bool compatible(void *, nmf_guid_t a, nmf_guid_t b)
{
    return a.d1 == b.d1 && a.d2 == b.d2;
}

// Its one type is no enum, flags or structure: it has no members.
bool member(void *, nmf_guid_t, size_t, nmf_type_member_t *)
{
    return false;
}

// ---- The builder -------------------------------------------------------------

// What a host would make; this one only counts and writes down.
struct Log {
    nmf_object_t made = 0;
    std::ostringstream text;
};

Log &log_of(void *user)
{
    return *static_cast<Log *>(user);
}

int graph(void *user, nmf_object_t parent, const char *name, nmf_object_t *out)
{
    *out = ++log_of(user).made;
    log_of(user).text << "graph #" << *out << " in #" << parent << " \"" << name << "\"\n";
    return 0;
}

int node(void *user, nmf_object_t graph, nmf_guid_t prototype, const char *name, int,
         nmf_object_t *out)
{
    *out = ++log_of(user).made;
    char guid[18];
    std::snprintf(guid, sizeof guid, "%08x-%08x", unsigned(prototype.d1), unsigned(prototype.d2));
    log_of(user).text << "node #" << *out << " in #" << graph << " " << guid << " \"" << name
                      << "\"\n";
    return 0;
}

int pulse(void *user, nmf_object_t owner, bool output, const char *name, nmf_object_t *out)
{
    *out = ++log_of(user).made;
    log_of(user).text << "pulse #" << *out << " of #" << owner << (output ? " out" : " in")
                      << " \"" << name << "\"\n";
    return 0;
}

int parameter(void *user, nmf_object_t owner, nmf_parameter_kind_t, nmf_guid_t,
              const char *name, nmf_object_t *out)
{
    *out = ++log_of(user).made;
    log_of(user).text << "parameter #" << *out << " of #" << owner << " \"" << name << "\"\n";
    return 0;
}

int store(void *user, nmf_object_t parameter, const nmf_store_t *value)
{
    log_of(user).text << "store #" << parameter << " " << value->size << " bytes\n";
    return 0;
}

int link(void *user, nmf_object_t graph, nmf_object_t from, nmf_object_t to, nmf_object_t *out)
{
    *out = ++log_of(user).made;
    log_of(user).text << "link #" << *out << " in #" << graph << " #" << from << " -> #" << to
                      << "\n";
    return 0;
}

int unlink(void *, nmf_object_t, nmf_object_t)
{
    return 0;
}

int connect(void *user, nmf_object_t from, nmf_object_t to)
{
    log_of(user).text << "connect #" << from << " -> #" << to << "\n";
    return 0;
}

int object(void *user, int class_id, const char *name, nmf_object_t *out)
{
    *out = ++log_of(user).made;
    log_of(user).text << "object #" << *out << " class " << class_id << " \"" << name << "\"\n";
    return 0;
}

int message(void *user, const char *name, uint32_t *index)
{
    *index = 0;
    log_of(user).text << "message \"" << name << "\"\n";
    return 0;
}

int operation(void *user, nmf_object_t graph, nmf_guid_t, const nmf_operation_function_t *,
              nmf_object_t *out, nmf_object_t parameters[3])
{
    *out = ++log_of(user).made;
    for (int i = 0; i < 3; i++)
        parameters[i] = ++log_of(user).made;
    log_of(user).text << "operation #" << *out << " in #" << graph << "\n";
    return 0;
}

// ---- Using it ------------------------------------------------------------------

bool read(const char *path, std::string &text)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream bytes;
    bytes << in.rdbuf();
    text = bytes.str();
    return bool(in);
}

int fail(const char *what, nmf_status_t status, nmf_diagnostic_t &d)
{
    std::cerr << what << ": " << nmf_status_name(status);
    if (d.path)
        std::cerr << ": " << d.path;
    if (d.detail)
        std::cerr << ": " << d.detail;
    std::cerr << "\n";
    nmf_diagnostic_release(&d);
    return 1;
}

// Start the behavior, send it every other input three times, and print what
// it does.
int run(const nmf_behavior_t *behavior)
{
    nmf_behavior_info_t info;
    nmf_behavior_describe(behavior, &info);
    nmf_world_t *world = nullptr;
    nmf_interpreter_t *interpreter = nullptr;
    nmf_status_t status = nmf_world_create(behavior, &world);
    if (status == NMF_OK)
        status = nmf_interpreter_create(behavior, world, &interpreter);
    std::vector<uint32_t> visits;
    if (info.start >= 0)
        visits.push_back(uint32_t(1) << info.start);
    for (int round = 0; round < 3; round++)
        for (size_t i = 0; i < info.members[NMF_MEMBER_INPUT]; i++)
            if (int(i) != info.start && int(i) != info.stop)
                visits.push_back(uint32_t(1) << i);
    uint64_t frame = 1;
    for (uint32_t pulses : visits) {
        if (status != NMF_OK)
            break;
        nmf_visit_result_t result;
        status = nmf_interpreter_visit(interpreter, pulses, frame++, 16, &result);
        size_t size;
        const char *trace = nmf_interpreter_trace(interpreter, &size);
        std::cout << "  visit " << pulses << " in frame " << frame - 1 << ": " << result.pulses
                  << " pulses\n";
        std::cout.write(trace, std::streamsize(size));
        nmf_interpreter_clear_trace(interpreter);
    }
    nmf_interpreter_destroy(interpreter);
    nmf_world_destroy(world);
    return status == NMF_OK ? 0 : 1;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 3 && argc != 4) {
        std::cerr << "Usage: " << argv[0] << " LIBRARY_DIR SCRIPT.nmf [BEHAVIORS.nmf]\n";
        return 1;
    }
    std::string text, behaviors;
    if (!read(argv[2], text) || (argc == 4 && !read(argv[3], behaviors))) {
        std::cerr << "Could not read the sources\n";
        return 1;
    }
    const nmf_source_t source = {"main.nmf", text.data(), text.size()};
    nmf_diagnostic_t d{};

    // The libraries, the standard declaration among them, from a directory.
    const char *directory = argv[1];
    nmf_library_path_t *path = nullptr;
    nmf_status_t status = nmf_library_path_create(&directory, 1, &path, &d);
    if (status != NMF_OK)
        return fail("libraries", status, d);
    std::unique_ptr<nmf_library_path_t, void (*)(nmf_library_path_t *)> kept(
        path, nmf_library_path_destroy);
    const nmf_libraries_t *libraries = nmf_library_path_libraries(path);

    // Build the script in the host.
    nmf_catalog_t catalog{};
    catalog.size = sizeof catalog;
    catalog.find = find;
    catalog.describe = describe;
    catalog.slot = slot;
    catalog.type = type;
    catalog.type_name = type_name;
    catalog.class_type = class_type;
    catalog.type_info = describe_type;
    catalog.compatible = compatible;
    catalog.lookup = lookup;
    catalog.member = member;
    Log log;
    nmf_builder_t builder{};
    builder.size = sizeof builder;
    builder.user = &log;
    builder.graph = graph;
    builder.node = node;
    builder.pulse = pulse;
    builder.parameter = parameter;
    builder.store = store;
    builder.link = link;
    builder.unlink = unlink;
    builder.connect = connect;
    builder.object = object;
    builder.message = message;
    builder.operation = operation;
    const nmf_host_t host = {sizeof host, &catalog, nullptr, &builder};
    nmf_script_t script;
    status = nmf_build_script(&source, 1, libraries, &host, nullptr, &script, &d);
    if (status != NMF_OK)
        return fail("build", status, d);
    std::cout << log.text.str() << "script #" << script.graph << ", " << script.objects
              << " objects, native feature mask " << script.features << "\n";

    // Run behaviors for reference.
    if (argc != 4)
        return 0;
    const nmf_source_t second = {"main.nmf", behaviors.data(), behaviors.size()};
    nmf_program_t *program = nullptr;
    status = nmf_program_analyze(&second, 1, libraries, &program, &d);
    if (status != NMF_OK)
        return fail("analyze", status, d);
    int failed = 0;
    for (size_t i = 0; i < nmf_program_behavior_count(program); i++) {
        nmf_behavior_info_t info;
        nmf_behavior_describe(nmf_program_behavior(program, i), &info);
        std::cout << "behavior " << info.name << "\n";
        failed |= run(nmf_program_behavior(program, i));
    }
    nmf_program_destroy(program);
    return failed;
}
