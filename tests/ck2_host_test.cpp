#include "host.h"
#include "CKAll.h"

#include <nmf/build.h>
#include <nmf/core.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

const CKGUID RelayGuid(0x302561c4, 0x0d282980);      // Nop
const CKGUID TargetBlockGuid(0xe13248d1, 0x76913219); // custom targetable BB with interleaved locals/settings
const CKGUID AddOpGuid(0x23474a66, 0x200a5837);       // Addition
const CKGUID PairStructGuid(0xe23248d1, 0x76913219);
const CKGUID ChunkTypeGuid(0xe33248d1, 0x76913219);

void require(bool condition, const char *description)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", description);
        std::exit(1);
    }
}

bool text(const char *actual, const char *expected)
{
    return actual && std::strcmp(actual, expected) == 0;
}

nmf_guid_t to_nmf(CKGUID g)
{
    return {g.d1, g.d2};
}

int live_object_count(CKContext &ctx)
{
    return ctx.GetObjectListByType(CKCID_OBJECT, TRUE).Size();
}

int nop_fn(const CKBehaviorContext &ctx)
{
    ctx.Behavior->ActivateInput(0, FALSE);
    ctx.Behavior->ActivateOutput(0, TRUE);
    return CKBR_OK;
}

CKERROR nop_proto(CKBehaviorPrototype **out)
{
    auto *proto = CreateCKBehaviorPrototype("Nop");
    proto->DeclareInput("In 0");
    proto->DeclareOutput("Out 0");
    proto->SetBehaviorFlags(
        (CK_BEHAVIOR_FLAGS)(CKBEHAVIOR_VARIABLEINPUTS | CKBEHAVIOR_VARIABLEOUTPUTS));
    proto->SetFunction(nop_fn);
    *out = proto;
    return CK_OK;
}

CKERROR target_block_proto(CKBehaviorPrototype **out)
{
    auto *proto = CreateCKBehaviorPrototype("TargetProbe");
    proto->DeclareInput("Go");
    proto->DeclareInput("Reset");
    proto->DeclareOutput("Done");
    proto->DeclareInParameter("Amount", CKPGUID_INT, "7");
    proto->DeclareOutParameter("Total", CKPGUID_INT);
    proto->DeclareLocalParameter("FirstLocal", CKPGUID_INT, "1");
    proto->DeclareSetting("FlagSetting", CKPGUID_BOOL, "TRUE");
    proto->DeclareLocalParameter("SecondLocal", CKPGUID_STRING, "hello");
    proto->SetBehaviorFlags(CKBEHAVIOR_TARGETABLE);
    proto->SetFunction(nop_fn);
    *out = proto;
    return CK_OK;
}

void declare_block(XObjectDeclarationArray *list, const char *name, CKGUID guid, CKDWORD version,
                   CK_CLASSID cid, CKDLL_CREATEPROTOFUNCTION make)
{
    auto *decl = CreateCKObjectDeclaration(const_cast<char *>(name));
    decl->SetType(CKDLL_BEHAVIORPROTOTYPE);
    decl->SetGuid(guid);
    decl->SetVersion(version);
    decl->SetCompatibleClassId(cid);
    decl->SetCreationFunction(make);
    CKStoreDeclaration(list, decl);
}

CKPluginInfo *plugin_info(int)
{
    static CKPluginInfo info{};
    info.m_Type = CKPLUGIN_BEHAVIOR_DLL;
    return &info;
}

void register_blocks(XObjectDeclarationArray *list)
{
    declare_block(list, "Nop", RelayGuid, 0x00010000, CKCID_BEOBJECT, nop_proto);
    declare_block(list, "TargetProbe", TargetBlockGuid, 0x00020003, CKCID_GROUP,
                  target_block_proto);
}

void add_int_op(CKContext *, CKParameterOut *res, CKParameterIn *p1, CKParameterIn *p2)
{
    int a = 0, b = 0;
    if (p1)
        p1->GetValue(&a);
    if (p2)
        p2->GetValue(&b);
    const int sum = a + b;
    res->SetValue(&sum, sizeof(sum));
}

void chunk_saveload(CKParameter *param, CKStateChunk **chunk, CKBOOL load)
{
    if (!param || !chunk)
        return;
    if (load) {
        CKStateChunk *in = *chunk;
        if (in && in->SeekIdentifier(0x4242)) {
            const int v = in->ReadInt();
            param->SetValue(&v, sizeof(v));
        }
    } else {
        CKStateChunk *out = CreateCKStateChunk(CKCID_PARAMETER, nullptr);
        out->StartWrite();
        out->WriteIdentifier(0x4242);
        int v = 0;
        param->GetValue(&v);
        out->WriteInt(v);
        out->CloseChunk();
        *chunk = out;
    }
}

void check_objects(CKContext &ctx)
{
    CKObject *beo = ctx.CreateObject(CKCID_BEOBJECT, "UniqueBeo");
    CKObject *e1 = ctx.CreateObject(CKCID_GROUP, "Hero");
    CKObject *e2 = ctx.CreateObject(CKCID_GROUP, "Duplicate");
    CKObject *e3 = ctx.CreateObject(CKCID_GROUP, "Duplicate");
    require(beo && e1 && e2 && e3, "create fixture objects");

    const nmf_objects_t objs = nmf_ck2_objects(ctx);
    uint32_t saved_id = 0;
    require(objs.named(objs.user, "Hero", CKCID_BEOBJECT, &saved_id) == 1 &&
                saved_id == e1->GetID(),
            "named resolves derived class");
    require(objs.named(objs.user, "Hero", CKCID_GROUP, &saved_id) == 1 &&
                saved_id == e1->GetID(),
            "named resolves exact class");
    require(objs.named(objs.user, "UniqueBeo", CKCID_GROUP, &saved_id) == 0,
            "named rejects base class for derived query");
    require(objs.named(objs.user, "Duplicate", CKCID_BEOBJECT, &saved_id) == 2,
            "named reports duplicate count");
    require(objs.named(objs.user, "Missing", CKCID_BEOBJECT, &saved_id) == 0,
            "named returns zero when missing");
    require(objs.saved(objs.user, e1->GetID()) == e1->GetID() &&
                objs.saved(objs.user, 0) == 0 && objs.saved(objs.user, 999999) == 0,
            "saved looks up live IDs");

    // Uncommitted objects created inside a builder transaction must be invisible to tx.objects().
    nmf_ck2_builder_t tx(ctx);
    nmf_builder_t b = tx.builder();
    nmf_objects_t tx_objs = tx.objects();
    nmf_object_t created_id = 0;
    require(b.object(b.user, CKCID_GROUP, "Transient", &created_id) == CK_OK && created_id != 0,
            "create transient object");
    require(tx_objs.named(tx_objs.user, "Transient", CKCID_BEOBJECT, &saved_id) == 0 &&
                tx_objs.saved(tx_objs.user, static_cast<uint32_t>(created_id)) == 0,
            "uncommitted created object excluded from transaction objects()");
    require(tx_objs.saved(tx_objs.user, e1->GetID()) == e1->GetID(),
            "pre-existing object still visible in transaction objects()");
    tx.rollback();
    require(ctx.GetObject(static_cast<CK_ID>(created_id)) == nullptr,
            "rolled back transient object destroyed");
}

void check_direct_builder_and_stores(CKContext &ctx)
{
    CKParameterManager *pm = ctx.GetParameterManager();
    XArray<CKGUID> pair_members;
    pair_members.PushBack(CKPGUID_INT);
    pair_members.PushBack(CKPGUID_PARAMETERTYPE);
    pair_members.PushBack(CKPGUID_GROUP);
    require(pm->RegisterNewStructure(PairStructGuid, "HostPair", "Num,Type,Ref", pair_members) ==
                CK_OK,
            "register test struct type");

    CKParameterTypeDesc chunk_desc{};
    chunk_desc.Guid = ChunkTypeGuid;
    chunk_desc.TypeName = "HostChunk";
    chunk_desc.Valid = TRUE;
    chunk_desc.DefaultSize = sizeof(int);
    chunk_desc.SaveLoadFunction = chunk_saveload;
    require(pm->RegisterParameterType(&chunk_desc) == CK_OK, "register chunk type");

    CKAttributeManager *am = ctx.GetAttributeManager();
    const CKAttributeType attr_idx = am->RegisterNewAttributeType("HostAttr", CKPGUID_INT);
    require(attr_idx >= 0, "register attribute type");

    CKObject *hero = ctx.GetObjectByNameAndClass("Hero", CKCID_GROUP);
    require(hero != nullptr, "find Hero");

    const int baseline_objects = live_object_count(ctx);
    nmf_ck2_builder_t tx(ctx);
    nmf_builder_t b = tx.builder();

    nmf_object_t script_id = 0, sub_id = 0, node_a = 0, node_b = 0;
    require(b.graph(b.user, 0, "RootScript", &script_id) == CK_OK && script_id != 0,
            "create root script");
    require(b.graph(b.user, script_id, "InnerGraph", &sub_id) == CK_OK && sub_id != 0,
            "create sub-graph");
    require(b.node(b.user, script_id, to_nmf(TargetBlockGuid), "Probe", 5, &node_a) == CK_OK,
            "create node with priority 5");
    require(b.node(b.user, script_id, to_nmf(RelayGuid), "Relay", 10, &node_b) == CK_OK,
            "create node with priority 10");

    auto *script = CKBehavior::Cast(ctx.GetObject(static_cast<CK_ID>(script_id)));
    auto *probe = CKBehavior::Cast(ctx.GetObject(static_cast<CK_ID>(node_a)));
    auto *relay = CKBehavior::Cast(ctx.GetObject(static_cast<CK_ID>(node_b)));
    require(script && probe && relay, "cast created behaviors");
    require(script->GetType() == CKBEHAVIORTYPE_SCRIPT && !script->IsUsingFunction(),
            "script flags");
    require(probe->GetType() == CKBEHAVIORTYPE_BASE && probe->IsUsingFunction() &&
                probe->GetVersion() == 0x00020003 && probe->GetCompatibleClassID() == CKCID_GROUP &&
                probe->GetPriority() == 5,
            "exact node metadata without pre-populated slots");
    require(probe->GetInputCount() == 0 && probe->GetOutputCount() == 0 &&
                probe->GetInputParameterCount() == 0 && probe->GetOutputParameterCount() == 0 &&
                probe->GetLocalParameterCount() == 0,
            "exact node starts with zero slots");
    require(script->GetSubBehavior(0) == relay && script->GetSubBehavior(1) == probe,
            "higher priority node sorted first");

    // Ordered pulse ports and zero-delay links.
    nmf_object_t s_in = 0, s_out = 0, p_in0 = 0, p_in1 = 0, p_out = 0, r_in = 0, r_out = 0;
    require(b.pulse(b.user, script_id, false, "Start", &s_in) == CK_OK &&
                b.pulse(b.user, script_id, true, "Finish", &s_out) == CK_OK &&
                b.pulse(b.user, node_a, false, "Go", &p_in0) == CK_OK &&
                b.pulse(b.user, node_a, false, "Reset", &p_in1) == CK_OK &&
                b.pulse(b.user, node_a, true, "Done", &p_out) == CK_OK &&
                b.pulse(b.user, node_b, false, "In", &r_in) == CK_OK &&
                b.pulse(b.user, node_b, true, "Out", &r_out) == CK_OK,
            "create ordered pulses");
    require(probe->GetInputCount() == 2 && text(probe->GetInput(0)->GetName(), "Go") &&
                text(probe->GetInput(1)->GetName(), "Reset"),
            "ordered pulse inputs");

    nmf_object_t l1 = 0, l2 = 0, l3 = 0;
    require(b.link(b.user, script_id, s_in, p_in0, &l1) == CK_OK &&
                b.link(b.user, script_id, p_out, r_in, &l2) == CK_OK &&
                b.link(b.user, script_id, r_out, s_out, &l3) == CK_OK,
            "create pulse links");
    auto *lnk1 = CKBehaviorLink::Cast(ctx.GetObject(static_cast<CK_ID>(l1)));
    require(lnk1 && lnk1->GetActivationDelay() == 0 && lnk1->GetInitialActivationDelay() == 0,
            "links have zero delay");
    // Invalid link direction must fail.
    nmf_object_t bad_link = 0;
    require(b.link(b.user, script_id, s_out, s_in, &bad_link) != CK_OK,
            "reject reversed graph IO link");

    // Parameters: IN, OUT, interleaved LOCAL / SETTING, and TARGET.
    nmf_object_t s_pin = 0, p_pin = 0, p_pout = 0, p_loc0 = 0, p_set1 = 0, p_loc2 = 0, p_tgt = 0;
    require(b.parameter(b.user, script_id, NMF_PARAMETER_IN, to_nmf(CKPGUID_INT), "OuterIn",
                        &s_pin) == CK_OK &&
                b.parameter(b.user, node_a, NMF_PARAMETER_IN, to_nmf(CKPGUID_INT), "Amount",
                            &p_pin) == CK_OK &&
                b.parameter(b.user, node_a, NMF_PARAMETER_OUT, to_nmf(CKPGUID_INT), "Total",
                            &p_pout) == CK_OK &&
                b.parameter(b.user, node_a, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_INT), "FirstLocal",
                            &p_loc0) == CK_OK &&
                b.parameter(b.user, node_a, NMF_PARAMETER_SETTING, to_nmf(CKPGUID_BOOL),
                            "FlagSetting", &p_set1) == CK_OK &&
                b.parameter(b.user, node_a, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_STRING),
                            "SecondLocal", &p_loc2) == CK_OK &&
                b.parameter(b.user, node_a, NMF_PARAMETER_TARGET, to_nmf(CKPGUID_GROUP),
                            "MyTarget", &p_tgt) == CK_OK,
            "create ordered parameters and target");
    require(probe->GetLocalParameterCount() == 3 &&
                text(probe->GetLocalParameter(0)->GetName(), "FirstLocal") &&
                !probe->IsLocalParameterSetting(0) &&
                text(probe->GetLocalParameter(1)->GetName(), "FlagSetting") &&
                probe->IsLocalParameterSetting(1) &&
                (probe->GetLocalParameter(1)->GetObjectFlags() & CK_PARAMETEROUT_SETTINGS) != 0 &&
                text(probe->GetLocalParameter(2)->GetName(), "SecondLocal") &&
                !probe->IsLocalParameterSetting(2),
            "interleaved local/setting order and flag");
    require(probe->IsUsingTarget() && probe->GetTargetParameter()->GetID() == p_tgt &&
                text(probe->GetTargetParameter()->GetName(), "MyTarget") &&
                probe->GetTargetParameter()->GetGUID() == CKPGUID_GROUP,
            "target parameter name and type");
    // Adding target to non-targetable node must fail.
    nmf_object_t bad_tgt = 0;
    require(b.parameter(b.user, node_b, NMF_PARAMETER_TARGET, to_nmf(CKPGUID_BEOBJECT), "Bad",
                        &bad_tgt) != CK_OK,
            "reject target on non-targetable node");

    // All 9 store forms.
    const int32_t int_val = 42;
    nmf_store_t st_bytes{};
    st_bytes.form = NMF_STORE_BYTES;
    st_bytes.bytes = &int_val;
    st_bytes.size = sizeof(int_val);
    require(b.store(b.user, p_loc0, &st_bytes) == CK_OK, "store BYTES");
    int32_t read_int = 0;
    require(probe->GetLocalParameterValue(0, &read_int) == CK_OK && read_int == 42,
            "read BYTES value");

    const char str_val[] = "hello world";
    nmf_store_t st_text{};
    st_text.form = NMF_STORE_TEXT;
    st_text.bytes = str_val;
    st_text.size = sizeof(str_val);
    require(b.store(b.user, p_loc2, &st_text) == CK_OK, "store TEXT");
    require(text(static_cast<const char *>(probe->GetLocalParameterReadDataPtr(2)), "hello world"),
            "read TEXT value");

    // SIZED: empty 0-byte buffer and non-empty buffer.
    nmf_object_t buf_empty = 0, buf_full = 0;
    require(b.parameter(b.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_VOIDBUF), "EmptyBuf",
                        &buf_empty) == CK_OK &&
                b.parameter(b.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_VOIDBUF),
                            "FullBuf", &buf_full) == CK_OK,
            "create buffer parameters");
    nmf_store_t st_empty{};
    st_empty.form = NMF_STORE_SIZED;
    require(b.store(b.user, buf_empty, &st_empty) == CK_OK, "store 0-byte SIZED");
    const uint8_t raw_bytes[5] = {1, 2, 3, 4, 5};
    nmf_store_t st_sized{};
    st_sized.form = NMF_STORE_SIZED;
    st_sized.bytes = raw_bytes;
    st_sized.size = sizeof(raw_bytes);
    require(b.store(b.user, buf_full, &st_sized) == CK_OK, "store non-empty SIZED");
    auto *p_buf_full = CKParameter::Cast(ctx.GetObject(static_cast<CK_ID>(buf_full)));
    require(p_buf_full && p_buf_full->GetDataSize() == 5 &&
                std::memcmp(p_buf_full->GetReadDataPtr(), raw_bytes, 5) == 0,
            "read SIZED value");

    // OBJECT and COPY.
    nmf_object_t ref_param = 0, copy_param = 0;
    require(b.parameter(b.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_GROUP), "Ref",
                        &ref_param) == CK_OK &&
                b.parameter(b.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_INT), "Copied",
                            &copy_param) == CK_OK,
            "create object and copy params");
    nmf_store_t st_obj{};
    st_obj.form = NMF_STORE_OBJECT;
    st_obj.object = hero->GetID();
    require(b.store(b.user, ref_param, &st_obj) == CK_OK, "store OBJECT");
    auto *p_ref = CKParameter::Cast(ctx.GetObject(static_cast<CK_ID>(ref_param)));
    require(p_ref && p_ref->GetValueObject() == hero, "read OBJECT value");
    st_obj.object = 0;
    require(b.store(b.user, ref_param, &st_obj) != CK_OK, "top-level null OBJECT rejected");

    nmf_store_t st_copy{};
    st_copy.form = NMF_STORE_COPY;
    st_copy.object = p_loc0;
    require(b.store(b.user, copy_param, &st_copy) == CK_OK, "store COPY");
    int32_t copied_int = 0;
    require(CKParameter::Cast(ctx.GetObject(static_cast<CK_ID>(copy_param)))->GetValue(&copied_int) ==
                    CK_OK &&
                copied_int == 42,
            "read COPY value");

    // MANAGER (message and attribute).
    uint32_t msg_idx = 0;
    require(b.message(b.user, "Ping", &msg_idx) == CK_OK, "add message type");
    nmf_object_t msg_param = 0, attr_param = 0;
    require(b.parameter(b.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_MESSAGE), "Msg",
                        &msg_param) == CK_OK &&
                b.parameter(b.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_ATTRIBUTE),
                            "Attr", &attr_param) == CK_OK,
            "create manager params");
    nmf_store_t st_msg{};
    st_msg.form = NMF_STORE_MANAGER;
    st_msg.manager = to_nmf(MESSAGE_MANAGER_GUID);
    st_msg.index = msg_idx;
    require(b.store(b.user, msg_param, &st_msg) == CK_OK, "store message MANAGER");
    int stored_msg = -1;
    require(CKParameter::Cast(ctx.GetObject(static_cast<CK_ID>(msg_param)))->GetValue(&stored_msg) ==
                    CK_OK &&
                stored_msg == static_cast<int>(msg_idx),
            "read message MANAGER value");
    nmf_store_t st_attr{};
    st_attr.form = NMF_STORE_MANAGER;
    st_attr.manager = to_nmf(ATTRIBUTE_MANAGER_GUID);
    st_attr.index = static_cast<uint32_t>(attr_idx);
    require(b.store(b.user, attr_param, &st_attr) == CK_OK, "store attribute MANAGER");

    // TYPE (CKPGUID_PARAMETERTYPE stores live CKParameterType index).
    nmf_object_t type_param = 0;
    require(b.parameter(b.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_PARAMETERTYPE),
                        "Kind", &type_param) == CK_OK,
            "create parameter-type param");
    nmf_store_t st_type{};
    st_type.form = NMF_STORE_TYPE;
    st_type.type = to_nmf(CKPGUID_FLOAT);
    require(b.store(b.user, type_param, &st_type) == CK_OK, "store TYPE");
    CKParameterType stored_type = -1;
    require(CKParameter::Cast(ctx.GetObject(static_cast<CK_ID>(type_param)))->GetValue(&stored_type) ==
                    CK_OK &&
                stored_type == pm->ParameterGuidToType(CKPGUID_FLOAT),
            "read TYPE live index");

    // MEMBERS (struct with int + parameter-type + null object).
    nmf_object_t struct_param = 0;
    require(b.parameter(b.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(PairStructGuid), "Pair",
                        &struct_param) == CK_OK,
            "create struct param");
    const int32_t m0_val = 99;
    nmf_store_member_t members[3]{};
    members[0].type = to_nmf(CKPGUID_INT);
    members[0].value.form = NMF_STORE_BYTES;
    members[0].value.bytes = &m0_val;
    members[0].value.size = sizeof(m0_val);
    members[1].type = to_nmf(CKPGUID_PARAMETERTYPE);
    members[1].value.form = NMF_STORE_TYPE;
    members[1].value.type = to_nmf(CKPGUID_INT);
    members[2].type = to_nmf(CKPGUID_GROUP);
    members[2].value.form = NMF_STORE_OBJECT;
    members[2].value.object = 0;
    nmf_store_t st_members{};
    st_members.form = NMF_STORE_MEMBERS;
    st_members.members = members;
    st_members.member_count = 3;
    require(b.store(b.user, struct_param, &st_members) == CK_OK, "store MEMBERS");
    CKStructHelper helper(CKParameter::Cast(ctx.GetObject(static_cast<CK_ID>(struct_param))));
    int32_t m0_read = 0;
    CKParameterType m1_read = -1;
    CK_ID m2_read = 123;
    require(helper.GetMemberCount() == 3 && helper[0]->GetValue(&m0_read) == CK_OK &&
                m0_read == 99 && helper[1]->GetValue(&m1_read) == CK_OK &&
                m1_read == pm->ParameterGuidToType(CKPGUID_INT) &&
                helper[2]->GetValue(&m2_read) == CK_OK && m2_read == 0,
            "read MEMBERS values");

    // CHUNK (valid subchunk + truncated chunk rejected).
    nmf_object_t chunk_param = 0;
    require(b.parameter(b.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(ChunkTypeGuid), "Sub",
                        &chunk_param) == CK_OK,
            "create chunk param");
    CKStateChunk *src_chunk = CreateCKStateChunk(CKCID_PARAMETER, nullptr);
    src_chunk->StartWrite();
    src_chunk->WriteIdentifier(0x4242);
    src_chunk->WriteInt(777);
    src_chunk->CloseChunk();
    const int buf_len = src_chunk->ConvertToBuffer(nullptr);
    std::vector<uint8_t> chunk_bytes(static_cast<size_t>(buf_len));
    src_chunk->ConvertToBuffer(chunk_bytes.data());
    DeleteCKStateChunk(src_chunk);
    nmf_store_t st_chunk{};
    st_chunk.form = NMF_STORE_CHUNK;
    st_chunk.bytes = chunk_bytes.data();
    st_chunk.size = chunk_bytes.size();
    require(b.store(b.user, chunk_param, &st_chunk) == CK_OK, "store CHUNK");
    int chunk_val = 0;
    require(CKParameter::Cast(ctx.GetObject(static_cast<CK_ID>(chunk_param)))->GetValue(&chunk_val) ==
                    CK_OK &&
                chunk_val == 777,
            "read CHUNK value");
    st_chunk.size = 4; // truncated
    require(b.store(b.user, chunk_param, &st_chunk) != CK_OK, "reject truncated CHUNK");

    // Data connections: shared source (In->In), direct source (Local->In), ordered destinations (Out->Local).
    nmf_object_t dest_a = 0, dest_b = 0;
    require(b.parameter(b.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_INT), "DestA",
                        &dest_a) == CK_OK &&
                b.parameter(b.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_INT), "DestB",
                            &dest_b) == CK_OK,
            "create destination locals");
    require(b.connect(b.user, s_pin, p_pin) == CK_OK &&
                b.connect(b.user, p_loc0, s_pin) == CK_OK &&
                b.connect(b.user, ref_param, p_tgt) == CK_OK &&
                b.connect(b.user, p_pout, dest_a) == CK_OK &&
                b.connect(b.user, p_pout, dest_b) == CK_OK,
            "connect shared, direct, target, and ordered destinations");
    auto *p_pout_obj = CKParameterOut::Cast(ctx.GetObject(static_cast<CK_ID>(p_pout)));
    require(p_pout_obj->GetDestinationCount() == 2 &&
                p_pout_obj->GetDestination(0)->GetID() == dest_a &&
                p_pout_obj->GetDestination(1)->GetID() == dest_b,
            "destination order preserved");
    int32_t chained = 0;
    require(probe->GetInputParameterValue(0, &chained) == CK_OK && chained == 42,
            "shared input reads through direct source");
    require(probe->GetTarget() == hero, "target parameter resolves Hero");

    // Parameter operation: Addition(int, int) -> int.
    require(pm->RegisterOperationType(AddOpGuid, "Addition") >= 0 &&
                pm->RegisterOperationFunction(AddOpGuid, CKPGUID_INT, CKPGUID_INT, CKPGUID_INT,
                                              add_int_op) == CK_OK,
            "register Addition operation");
    nmf_operation_function_t add_sig{to_nmf(CKPGUID_INT), to_nmf(CKPGUID_INT), to_nmf(CKPGUID_INT)};
    nmf_object_t op_id = 0, op_params[3]{};
    require(b.operation(b.user, script_id, to_nmf(AddOpGuid), &add_sig, &op_id, op_params) == CK_OK &&
                op_id != 0 && op_params[0] && op_params[1] && op_params[2],
            "create parameter operation");
    require(b.connect(b.user, p_loc0, op_params[0]) == CK_OK &&
                b.connect(b.user, copy_param, op_params[1]) == CK_OK,
            "wire operation inputs");
    auto *op_out = CKParameterOut::Cast(ctx.GetObject(static_cast<CK_ID>(op_params[2])));
    int32_t op_sum = 0;
    require(op_out && op_out->GetValue(&op_sum, TRUE) == CK_OK && op_sum == 84,
            "parameter operation evaluates 42 + 42 == 84");

    // Commit, then verify mutation + rollback against the committed objects.
    tx.commit();
    const int committed_objects = live_object_count(ctx);
    const int committed_pins = script->GetInputParameterCount();
    const int committed_pouts = script->GetOutputParameterCount();
    require(committed_objects > baseline_objects, "committed objects remain alive");

    nmf_object_t leaked_node = 0, leaked_dest = 0;
    {
        nmf_ck2_builder_t tx2(ctx);
        nmf_builder_t b2 = tx2.builder();
        nmf_object_t extra_node = 0, extra_dest = 0;
        require(b2.node(b2.user, script_id, to_nmf(RelayGuid), "Temporary", 0, &extra_node) == CK_OK,
                "add node to existing graph");
        require(b2.parameter(b2.user, script_id, NMF_PARAMETER_LOCAL, to_nmf(CKPGUID_INT),
                             "TempDest", &extra_dest) == CK_OK,
                "add temp destination");
        leaked_node = extra_node;
        leaked_dest = extra_dest;
        require(b2.connect(b2.user, p_pout, extra_dest) == CK_OK,
                "add destination to pre-existing pout");
        require(b2.connect(b2.user, copy_param, s_pin) == CK_OK,
                "re-point pre-existing pin");
        require(b2.unlink(b2.user, script_id, l2) == CK_OK,
                "unlink pre-existing link");
        require(b2.expose_parameter(b2.user, script_id, p_pin) == CK_OK &&
                    b2.expose_parameter(b2.user, script_id, p_pout) == CK_OK &&
                    script->GetInputParameter(committed_pins) == probe->GetInputParameter(0) &&
                    script->GetOutputParameter(committed_pouts) == p_pout_obj,
                "expose pre-existing parameters");
        require(script->GetSubBehaviorLinkCount() == 2 && p_pout_obj->GetDestinationCount() == 3,
                "pre-existing mutations visible before rollback");
        // Destroy tx2 without commit() -> automatic RAII rollback.
    }
    require(live_object_count(ctx) == committed_objects &&
                ctx.GetObject(static_cast<CK_ID>(leaked_node)) == nullptr &&
                ctx.GetObject(static_cast<CK_ID>(leaked_dest)) == nullptr,
            "RAII rollback restores exact live object count");
    require(script->GetSubBehaviorLinkCount() == 3 &&
                p_pout_obj->GetDestinationCount() == 2 &&
                CKParameterIn::Cast(ctx.GetObject(static_cast<CK_ID>(s_pin)))->GetDirectSource()->GetID() ==
                    p_loc0,
            "RAII rollback restores pre-existing links, destinations, and sources");
    require(script->GetInputParameterCount() == committed_pins &&
                script->GetOutputParameterCount() == committed_pouts &&
                probe->GetInputParameter(0)->GetOwner() == probe && p_pout_obj->GetOwner() == probe,
            "RAII rollback removes exposures and preserves the original owners");

    // Clean up committed script objects.
    ctx.DestroyObject(static_cast<CK_ID>(script_id), CK_DESTROY_NONOTIFY);
}

void check_build_script_and_mid_failure_rollback(CKContext &ctx, const char *library_dir)
{
    nmf_diagnostic_t d{};
    nmf_library_path_t *lib_path = nullptr;
    require(nmf_library_path_create(&library_dir, 1, &lib_path, &d) == NMF_OK, "load libraries");
    const nmf_libraries_t *libraries = nmf_library_path_libraries(lib_path);

    // 1. Build a valid NMF script into CK2 and execute it.
    const std::string valid_src =
        "import Logics as L;\n"
        "script Pipe on none {\n"
        "    in Start;\n"
        "    out Done;\n"
        "    in Sample;\n"
        "    out Late;\n"
        "    pin Recipient: Group;\n"
        "    node a: L.Nop;\n"
        "    node b: L.Nop;\n"
        "    node targeted: prototype<guid\"e13248d1-76913219\">;\n"
        "    pulse Hop;\n"
        "    pulse Unused;\n"
        "    expose targeted.pin[0] as pin AmountAlias;\n"
        "    expose targeted.pout[0] as pout TotalAlias;\n"
        "    link Start -> a.in[0];\n"
        "    link a.out[0] -> Hop;\n"
        "    link Hop -> b.in[0];\n"
        "    link b.out[0] -> Done;\n"
        "    link Recipient -> targeted.target[0];\n"
        "    link queued = Sample -> Late { current_delay: 2, initial_delay: 7 };\n"
        "}\n";
    nmf_source_t src{"pipe.nmf", valid_src.data(), valid_src.size()};

    const int before = live_object_count(ctx);
    nmf_ck2_builder_t tx(ctx);
    nmf_catalog_t cat = tx.catalog();
    nmf_objects_t objs = tx.objects();
    nmf_builder_t b = tx.builder();
    nmf_host_t host{sizeof(host), &cat, &objs, &b};
    nmf_script_t out{};
    const nmf_status_t st = nmf_build_script(&src, 1, libraries, &host, nullptr, &out, &d);
    if (st != NMF_OK) {
        std::fprintf(stderr, "nmf_build_script failed: %s\n", d.detail ? d.detail : "");
        nmf_diagnostic_release(&d);
        require(false, "nmf_build_script valid script");
    }
    tx.commit();
    auto *pipe = CKBehavior::Cast(ctx.GetObject(static_cast<CK_ID>(out.graph)));
    require(pipe && text(pipe->GetName(), "Pipe") && pipe->GetSubBehaviorCount() == 4 &&
                pipe->GetSubBehaviorLinkCount() == 5,
            "nmf_build_script constructed Pipe graph");
    auto *hop = pipe->GetSubBehavior(3);
    require(hop && text(hop->GetName(), "Hop"), "only the linked pulse creates a relay");
    auto *queued = pipe->GetSubBehaviorLink(4);
    require(queued && queued->GetActivationDelay() == 2 && queued->GetInitialActivationDelay() == 7,
            "nmf_build_script created the delayed link with distinct current and initial delays");
    auto *targeted = pipe->GetSubBehavior(2);
    auto *target = targeted ? targeted->GetTargetParameter() : nullptr;
    require(targeted && targeted->GetPrototypeGuid() == TargetBlockGuid && target && target->GetGUID() == CKPGUID_GROUP &&
                target->GetSharedSource() == pipe->GetInputParameter(0),
            "nmf_build_script bound the exact prototype GUID and connected its target");
    auto *amount = pipe->GetInputParameter(1);
    auto *total = pipe->GetOutputParameter(0);
    require(amount && amount == targeted->GetInputParameter(0) &&
                amount->GetOwner() == targeted && text(amount->GetName(), "Amount") &&
                total && total == targeted->GetOutputParameter(0) &&
                total->GetOwner() == targeted && text(total->GetName(), "Total"),
            "exposed parameters retain their native identity, owner and name");
    pipe->ActivateInput(0, TRUE);
    pipe->Execute(16.0f);
    require(pipe->IsOutputActive(0) != FALSE, "the internal pulse relays activation to Done");

    // 2. Mid-build failure (dangling object(file_id: 999999)) must leave zero leaked objects after rollback.
    const int before_fail = live_object_count(ctx);
    const std::string bad_src =
        "import types as T;\n"
        "import Logics as L;\n"
        "script Broken on none {\n"
        "    in Start;\n"
        "    out Done;\n"
        "    node a: L.Nop;\n"
        "    local missing: T.Group = object(file_id: 999999);\n"
        "    link Start -> a.in[0];\n"
        "    link a.out[0] -> Done;\n"
        "}\n";
    nmf_source_t bad{"broken.nmf", bad_src.data(), bad_src.size()};
    {
        nmf_ck2_builder_t fail_tx(ctx);
        nmf_catalog_t fcat = fail_tx.catalog();
        nmf_objects_t fobjs = fail_tx.objects();
        nmf_builder_t fb = fail_tx.builder();
        nmf_host_t fhost{sizeof(fhost), &fcat, &fobjs, &fb};
        nmf_script_t fout{};
        const nmf_status_t fst = nmf_build_script(&bad, 1, libraries, &fhost, nullptr, &fout, &d);
        require(fst == NMF_HOST_FAILED && fail_tx.created_count() > 0,
                "mid-build host failure occurs after partial allocation");
        nmf_diagnostic_release(&d);
        fail_tx.rollback();
        require(fail_tx.created_count() == 0, "rollback clears created count");
    }
    require(live_object_count(ctx) == before_fail,
            "mid-build failure rollback leaves CKContext live object count unchanged");

    ctx.DestroyObject(pipe);
    (void)before;
    nmf_library_path_destroy(lib_path);
}

} // namespace

int main(int argc, char **argv)
{
    require(argc == 2, "usage: test_nmf_ck2_host LIBRARY_DIR");
    require(CKStartUp() == CK_OK, "CK2 startup");
    require(CKGetPluginManager()->RegisterStaticPlugin("NeMoFlow host fixture", nullptr,
                                                       plugin_info, nullptr, register_blocks) ==
                CK_OK,
            "register fixture blocks");
    CKContext *context = nullptr;
    require(CKCreateContext(&context, nullptr, 0, 0) == CK_OK && context, "create context");

    check_objects(*context);
    check_direct_builder_and_stores(*context);
    check_build_script_and_mid_failure_rollback(*context, argv[1]);

    CKCloseContext(context);
    CKShutdown();
    return 0;
}
