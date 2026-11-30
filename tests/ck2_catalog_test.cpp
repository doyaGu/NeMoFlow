#include "catalog.h"
#include "CKAll.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

const CKGUID Mixed(0xab3248d1, 0x76913219);
const CKGUID Duplicate(0xac3248d1, 0x76913219);
const CKGUID BinaryDefault(0xad3248d1, 0x76913219);

void require(bool condition, const char *description)
{
    if (!condition) {
        std::fprintf(stderr, "%s\n", description);
        std::exit(1);
    }
}

bool equal(nmf_guid_t guid, CKGUID expected)
{
    return guid.d1 == expected.d1 && guid.d2 == expected.d2;
}

bool text(const char *actual, const char *expected)
{
    return actual && std::strcmp(actual, expected) == 0;
}

CKERROR mixed_prototype(CKBehaviorPrototype **out)
{
    auto *proto = CreateCKBehaviorPrototype("Mixed");
    proto->DeclareInput("Start");
    proto->DeclareOutput("Done");
    proto->DeclareInParameter("Count", CKPGUID_INT, "10");
    proto->DeclareOutParameter("Result", CKPGUID_INT);
    proto->DeclareLocalParameter("First", CKPGUID_INT, "1");
    proto->DeclareSetting("Enabled", CKPGUID_BOOL, "TRUE");
    proto->DeclareLocalParameter("Second", CKPGUID_INT, "2");
    proto->SetBehaviorFlags(CKBEHAVIOR_VARIABLEINPUTS);
    *out = proto;
    return CK_OK;
}

CKERROR binary_prototype(CKBehaviorPrototype **out)
{
    auto *proto = CreateCKBehaviorPrototype("Binary default");
    int value = 42;
    proto->DeclareLocalParameter("Binary", CKPGUID_INT, &value, sizeof(value));
    *out = proto;
    return CK_OK;
}

void declaration(XObjectDeclarationArray *list, const char *name, CKGUID guid,
                 CKDLL_CREATEPROTOFUNCTION make)
{
    auto *decl = CreateCKObjectDeclaration(const_cast<char *>(name));
    decl->SetType(CKDLL_BEHAVIORPROTOTYPE);
    decl->SetGuid(guid);
    decl->SetVersion(0x00020001);
    decl->SetCompatibleClassId(CKCID_3DENTITY);
    decl->SetCreationFunction(make);
    CKStoreDeclaration(list, decl);
}

CKPluginInfo *plugin(int)
{
    static CKPluginInfo info = {};
    info.m_Type = CKPLUGIN_BEHAVIOR_DLL;
    return &info;
}

void declarations(XObjectDeclarationArray *list)
{
    declaration(list, "Mixed", Mixed, mixed_prototype);
    declaration(list, "Binary default", BinaryDefault, binary_prototype);
}

void duplicate_declaration(XObjectDeclarationArray *list)
{
    declaration(list, "Mixed", Duplicate, mixed_prototype);
}

void check_prototypes(const nmf_catalog_t &c)
{
    const auto found = c.find(c.user, "Mixed");
    require(found && found == c.lookup(c.user, {Mixed.d1, Mixed.d2}), "lookup by name and GUID");
    require(!c.find(c.user, "Unknown block") && !c.lookup(c.user, {0, 0}), "unknown prototype");
    nmf_prototype_info_t p{};
    require(c.describe(c.user, found, &p) == CK_OK && equal(p.guid, Mixed) &&
                text(p.name, "Mixed") && p.version == 0x00020001 && p.compatible_class == CKCID_3DENTITY &&
                p.flags == CKBEHAVIOR_VARIABLEINPUTS,
            "prototype identity and metadata");
    require(p.slots[NMF_SLOT_PULSE_IN] == 1 && p.slots[NMF_SLOT_PULSE_OUT] == 1 &&
                p.slots[NMF_SLOT_IN] == 1 && p.slots[NMF_SLOT_OUT] == 1 && p.slots[NMF_SLOT_LOCAL] == 3,
            "prototype slot counts");
    nmf_slot_info_t slot{};
    require(c.slot(c.user, found, NMF_SLOT_PULSE_IN, 0, &slot) == CK_OK && text(slot.name, "Start"),
            "pulse input");
    require(c.slot(c.user, found, NMF_SLOT_PULSE_OUT, 0, &slot) == CK_OK && text(slot.name, "Done"),
            "pulse output");
    require(c.slot(c.user, found, NMF_SLOT_IN, 0, &slot) == CK_OK && text(slot.name, "Count") &&
                equal(slot.type, CKPGUID_INT) && text(slot.value, "10") && !slot.literal,
            "input parameter default text");
    require(c.slot(c.user, found, NMF_SLOT_OUT, 0, &slot) == CK_OK && text(slot.name, "Result") &&
                !slot.value, "output without a default");
    const char *names[] = {"First", "Enabled", "Second"};
    for (size_t i = 0; i < 3; ++i)
        require(c.slot(c.user, found, NMF_SLOT_LOCAL, i, &slot) == CK_OK &&
                    text(slot.name, names[i]) && slot.setting == (i == 1), "interleaved locals and settings");
    require(c.slot(c.user, found, NMF_SLOT_LOCAL, 3, &slot) != CK_OK, "out-of-range slot");
    const auto binary = c.find(c.user, "Binary default");
    require(binary && c.slot(c.user, binary, NMF_SLOT_LOCAL, 0, &slot) == CKERR_NOTIMPLEMENTED,
            "binary default must not be reported as absent");

    require(CKGetPluginManager()->RegisterStaticPlugin("NeMoFlow duplicate", nullptr, plugin,
                                                       nullptr, duplicate_declaration) == CK_OK,
            "register duplicate name");
    require(!c.find(c.user, "Mixed") && c.lookup(c.user, {Mixed.d1, Mixed.d2}) == found &&
                c.lookup(c.user, {Duplicate.d1, Duplicate.d2}), "ambiguous names still bind by GUID");
    require(CKRemovePrototypeDeclaration(CKGetObjectDeclarationFromGuid(Mixed)) == CK_OK &&
                c.describe(c.user, found, &p) != CK_OK, "an unloaded entry can no longer be described");
}

void check_types(CKContext &ctx, const nmf_catalog_t &c)
{
    auto *manager = ctx.GetParameterManager();
    nmf_guid_t type{};
    nmf_type_info_t info{};
    require(c.type(c.user, "Integer", &type) && equal(type, CKPGUID_INT) &&
                text(c.type_name(c.user, type), "Integer") && c.type_info(c.user, type, &info) &&
                info.size == sizeof(int) && !info.members, "primitive type round trip");
    require(c.class_type(c.user, CKCID_BEOBJECT, &type) && equal(type, CKPGUID_BEOBJECT) &&
                c.type_info(c.user, type, &info) && info.object_class == CKCID_BEOBJECT &&
                !c.class_type(c.user, -1, &type),
            "object class to parameter type");
    require(c.compatible(c.user, type, {type.d1, type.d2}) &&
                !c.compatible(c.user, type, {CKPGUID_INT.d1, CKPGUID_INT.d2}) &&
                !c.compatible(c.user, {0, 0}, {0, 0}), "type compatibility");

    const CKGUID flags(0xca3248d1, 0x76913219);
    const CKGUID enumeration(0xcb3248d1, 0x76913219);
    const CKGUID structure(0xcc3248d1, 0x76913219);
    require(manager->RegisterNewFlags(flags, "Fixture flags", "Fast=1,Loud=2") == CK_OK &&
                manager->RegisterNewEnum(enumeration, "Fixture enum", "Slow=1,Quick=2") == CK_OK,
            "register member types");
    XArray<CKGUID> members;
    members.PushBack(CKPGUID_INT);
    members.PushBack(CKPGUID_FLOAT);
    require(manager->RegisterNewStructure(structure, "Fixture pair", "Count,Rate", members) == CK_OK,
            "register structure type");

    nmf_type_member_t member{};
    require(c.type_info(c.user, {flags.d1, flags.d2}, &info) && info.members == 2 &&
                (info.flags & NMF_TYPE_FLAGS) &&
                c.member(c.user, {flags.d1, flags.d2}, 1, &member) && text(member.name, "Loud") && member.value == 2,
            "flags callback");
    require(c.type_info(c.user, {enumeration.d1, enumeration.d2}, &info) && info.members == 2 &&
                (info.flags & NMF_TYPE_ENUM) &&
                c.member(c.user, {enumeration.d1, enumeration.d2}, 0, &member) && text(member.name, "Slow") &&
                member.value == 1, "enum callback");
    require(c.type_info(c.user, {structure.d1, structure.d2}, &info) && info.members == 2 &&
                (info.flags & NMF_TYPE_STRUCT) &&
                c.member(c.user, {structure.d1, structure.d2}, 1, &member) &&
                text(member.name, "Rate") && equal(member.type, CKPGUID_FLOAT) &&
                !c.member(c.user, {structure.d1, structure.d2}, 2, &member), "structure callback");
}

void dummy_op(CKContext *, CKParameterOut *, CKParameterIn *, CKParameterIn *)
{
}

void check_operations(CKContext &ctx, const nmf_catalog_t &c)
{
    auto *manager = ctx.GetParameterManager();
    const CKGUID op_guid(0xce3248d1, 0x76913219);
    const CKGUID missing_guid(0xcf3248d1, 0x76913219);

    size_t count = 99;
    require(!c.operation(c.user, {missing_guid.d1, missing_guid.d2}, &count) && count == 0,
            "unknown operation returns NULL and zero count");
    nmf_operation_function_t fn{};
    require(!c.operation_function(c.user, {missing_guid.d1, missing_guid.d2}, 0, &fn),
            "unknown operation function returns false");

    // Register a custom type derived from Float so CK2's GetAvailableOperationsDesc()
    // expands Float results to include this derived type.
    const CKGUID derived_float(0xd03248d1, 0x76913219);
    CKParameterTypeDesc derived_desc{};
    derived_desc.Guid = derived_float;
    derived_desc.DerivedFrom = CKPGUID_FLOAT;
    derived_desc.TypeName = "Derived Float";
    derived_desc.Valid = TRUE;
    derived_desc.DefaultSize = sizeof(float);
    require(manager->RegisterParameterType(&derived_desc) == CK_OK, "register derived float");

    require(manager->RegisterOperationType(op_guid, "Fixture Op") >= 0, "register operation type");
    // Register (Float, Int, Int) — must NOT leak synthetic (Derived Float, Int, Int) or (Time, Int, Int).
    require(manager->RegisterOperationFunction(op_guid, CKPGUID_FLOAT, CKPGUID_INT, CKPGUID_INT,
                                               dummy_op) == CK_OK,
            "register base float op");
    // Register BOTH base (Object, Int, None) AND derived (Group, Int, None) with the SAME function
    // pointer to ensure explicitly registered derived results are preserved while synthetic ones are stripped.
    require(manager->RegisterOperationFunction(op_guid, CKPGUID_OBJECT, CKPGUID_INT, CKPGUID_NONE,
                                               dummy_op) == CK_OK,
            "register base object op");
    require(manager->RegisterOperationFunction(op_guid, CKPGUID_GROUP, CKPGUID_INT, CKPGUID_NONE,
                                               dummy_op) == CK_OK,
            "register derived group op");

    // Verify CK2's raw query actually expanded derived results beyond the 3 registered functions.
    const int raw_count = manager->GetAvailableOperationsDesc(op_guid, nullptr, nullptr, nullptr, nullptr);
    require(raw_count > 3, "CK2 raw query expands derived result types");

    require(text(c.operation(c.user, {op_guid.d1, op_guid.d2}, &count), "Fixture Op") && count == 3,
            "exact operation function count strips synthetic derived expansions");

    bool saw_float = false, saw_obj = false, saw_group = false;
    for (size_t i = 0; i < count; ++i) {
        require(c.operation_function(c.user, {op_guid.d1, op_guid.d2}, i, &fn),
                "enumerate exact operation function");
        if (equal(fn.result, CKPGUID_FLOAT) && equal(fn.input1, CKPGUID_INT) &&
            equal(fn.input2, CKPGUID_INT))
            saw_float = true;
        else if (equal(fn.result, CKPGUID_OBJECT) && equal(fn.input1, CKPGUID_INT) &&
                 equal(fn.input2, CKPGUID_NONE))
            saw_obj = true;
        else if (equal(fn.result, CKPGUID_GROUP) && equal(fn.input1, CKPGUID_INT) &&
                 equal(fn.input2, CKPGUID_NONE))
            saw_group = true;
        else
            require(false, "unexpected synthetic or mismatched operation signature");
    }
    require(saw_float && saw_obj && saw_group, "all three registered signatures present");
    require(!c.operation_function(c.user, {op_guid.d1, op_guid.d2}, count, &fn),
            "out-of-range operation function index");

    require(manager->UnRegisterOperationFunction(op_guid, CKPGUID_GROUP, CKPGUID_INT,
                                                 CKPGUID_NONE) == CK_OK,
            "unregister one function");
    require(text(c.operation(c.user, {op_guid.d1, op_guid.d2}, &count), "Fixture Op") && count == 2,
            "unregistered function disappears");

    require(manager->UnRegisterOperationType(op_guid) == CK_OK, "unregister operation type");
    require(!c.operation(c.user, {op_guid.d1, op_guid.d2}, &count) && count == 0,
            "unregistered operation returns NULL");
}

} // namespace

int main()
{
    require(CKStartUp() == CK_OK, "CK2 startup");
    require(CKGetPluginManager()->RegisterStaticPlugin("NeMoFlow catalog", nullptr, plugin,
                                                       nullptr, declarations) == CK_OK,
            "register catalog fixture");
    CKContext *context = nullptr;
    require(CKCreateContext(&context, nullptr, 0, 0) == CK_OK && context, "create context");
    const auto catalog = nmf_ck2_catalog(*context);
    check_prototypes(catalog);
    check_types(*context, catalog);
    check_operations(*context, catalog);
    CKCloseContext(context);
    CKShutdown();
}
