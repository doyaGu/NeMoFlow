#include "block_effects.h"

#include <string.h>

static const struct {
    const char *word, *label;
} domain_table[NMF_DOMAIN_COUNT] = {
    [NMF_DOMAIN_UNKNOWN] = {NULL, "unknown host resource"},
    [NMF_DOMAIN_RANDOM] = {"random", "random source"},
    [NMF_DOMAIN_MESSAGE] = {"message", "message queue"},
    [NMF_DOMAIN_TRANSFORM] = {"transform", "entity transform"},
    [NMF_DOMAIN_VISIBILITY] = {"visibility", "entity visibility"},
    [NMF_DOMAIN_MATERIAL] = {"material", "material state"},
    [NMF_DOMAIN_UI] = {"ui", "interface state"},
    [NMF_DOMAIN_SCRIPT] = {"script", "script activation"},
    [NMF_DOMAIN_ARRAY] = {"array", "array storage"},
    [NMF_DOMAIN_GROUP] = {"group", "group membership"},
    [NMF_DOMAIN_AUDIO] = {"audio", "sound playback"},
    [NMF_DOMAIN_PHYSICS] = {"physics", "physics constraints"},
    [NMF_DOMAIN_SCENE] = {"scene", "scene graph"},
    [NMF_DOMAIN_RENDER] = {"render", "render environment"},
    [NMF_DOMAIN_DATABASE] = {"database", "database storage"},
    [NMF_DOMAIN_CONSOLE] = {"console", "console output"},
    [NMF_DOMAIN_INPUT] = {"input", "input device"},
};

const char *nmf_effect_domain_word(nmf_effect_domain_t domain)
{
    return domain > NMF_DOMAIN_UNKNOWN && domain < NMF_DOMAIN_COUNT ? domain_table[domain].word : NULL;
}

const char *nmf_effect_domain_label(nmf_effect_domain_t domain)
{
    return domain < NMF_DOMAIN_COUNT ? domain_table[domain].label : "unknown host resource";
}

bool nmf_effect_domain_parse(nmf_text_t text, nmf_effect_domain_t *out)
{
    for (int i = 1; i < NMF_DOMAIN_COUNT; i++)
        if (nmf_text_is(text, domain_table[i].word)) {
            *out = (nmf_effect_domain_t)i;
            return true;
        }
    return false;
}

const char *nmf_effect_access_word(nmf_effect_access_t access)
{
    switch (access) {
    case NMF_EFFECT_READ: return "read";
    case NMF_EFFECT_WRITE: return "write";
    case NMF_EFFECT_STRUCTURE: return "structure";
    }
    return NULL;
}

const char *nmf_effect_access_summary(nmf_effect_access_t access)
{
    switch (access) {
    case NMF_EFFECT_READ: return "resource-read";
    case NMF_EFFECT_WRITE: return "resource-write";
    case NMF_EFFECT_STRUCTURE: return "structure";
    }
    return "unknown";
}

bool nmf_effect_access_parse(nmf_text_t text, nmf_effect_access_t *out)
{
    if (nmf_text_is(text, "read")) { *out = NMF_EFFECT_READ; return true; }
    if (nmf_text_is(text, "write")) { *out = NMF_EFFECT_WRITE; return true; }
    if (nmf_text_is(text, "structure")) { *out = NMF_EFFECT_STRUCTURE; return true; }
    return false;
}

static bool same_opt_str(const char *a, const char *b)
{
    return a == b || (a && b && !strcmp(a, b));
}

bool nmf_host_effect_equal(const nmf_host_effect_t *a, const nmf_host_effect_t *b)
{
    return a->domain == b->domain && a->access == b->access && a->on_target == b->on_target &&
           same_opt_str(a->pin, b->pin) && same_opt_str(a->hierarchy, b->hierarchy);
}

static const nmf_block_effect_spec_t audited_effects[] = {
    {{0x1616120fu, 0x5b2f48ceu}, 131072u, "2D Picking", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x055b29feu, 0x662d5ca0u}, 131072u, "2D Text", {{NMF_DOMAIN_UI, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x4c7e7bc3u, 0x0b693155u}, 65536u, "Activate Script", {{NMF_DOMAIN_SCRIPT, NMF_EFFECT_WRITE, false, "Script", NULL, false}}, 1, NULL},
    {{0x1c7e5dc6u, 0x3f6423c2u}, 65536u, "Add Row", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_STRUCTURE, true, NULL, NULL, false}}, 1, NULL},
    {{0x00024125u, 0x785420abu}, 65536u, "Add To Group", {{NMF_DOMAIN_GROUP, NMF_EFFECT_WRITE, false, "Group", NULL, false}}, 1, NULL},
    {{0x6bb8699au, 0x29fb6a4bu}, 65541u, "Bezier Progression", {{0}}, 0, NULL},
    {{0xd02d67ddu, 0x10211fddu}, 65536u, "Binary Memory", {{0}}, 0, NULL},
    {{0xeb506901u, 0x984afcccu}, 65536u, "Binary Switch", {{0}}, 0, NULL},
    {{0x64154401u, 0x76cf37afu}, 65536u, "Box Box Intersection", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x3d6c4ae1u, 0x72ae2cd6u}, 131072u, "Broadcast Message", {{NMF_DOMAIN_MESSAGE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x4bc209b8u, 0x5b3679b0u}, 131072u, "Calculator", {{0}}, 0, NULL},
    {{0xf56d92efu, 0x41eb20c1u}, 65536u, "Change Texture Video Format", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x07253edbu, 0x4d1237edu}, 65536u, "Change Value If", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x61226639u, 0x6d390cb7u}, 65536u, "Check For Message", {{NMF_DOMAIN_MESSAGE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x35c9352fu, 0x7b1a193bu}, 65536u, "Clear Array", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_STRUCTURE, true, NULL, NULL, false}}, 1, NULL},
    {{0x419602ecu, 0x7822779eu}, 65536u, "Collection Iterator", {{0}}, 0, NULL},
    {{0x998f000fu, 0xf000f899u}, 131072u, "Counter", {{0}}, 0, NULL},
    {{0x4bcd2f9du, 0x382652e2u}, 131072u, "Create String", {{0}}, 0, NULL},
    {{0x936334fcu, 0xf243684fu}, 65536u, "Create System Font", {{NMF_DOMAIN_UI, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x160f4b7du, 0x67de224eu}, 65536u, "Deactivate Object", {{NMF_DOMAIN_SCENE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x14367c05u, 0x635b24f9u}, 65536u, "Deactivate Script", {{NMF_DOMAIN_SCRIPT, NMF_EFFECT_WRITE, false, "Script", NULL, false}}, 1, NULL},
    {{0x15d472a5u, 0x3bea409fu}, 131072u, "Delayer", {{0}}, 0, NULL},
    {{0x0cba3195u, 0x53440e4cu}, 65536u, "Delete Dynamic Objects", {{NMF_DOMAIN_SCENE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x53bf75aau, 0x770c7021u}, 65536u, "DeleteCollisionSurfaces", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x706c5a40u, 0x5bb31a0bu}, 65536u, "Execute Script", {{NMF_DOMAIN_SCRIPT, NMF_EFFECT_WRITE, false, "Script", NULL, false}}, 1, NULL},
    {{0x4445257bu, 0x70016c57u}, 65536u, "Fill Group By Class", {{NMF_DOMAIN_SCENE, NMF_EFFECT_READ, false, NULL, NULL, false}, {NMF_DOMAIN_GROUP, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 2, NULL},
    {{0x33b99f51u, 0x07d95c45u}, 65536u, "Get Cell", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_READ, true, NULL, NULL, false}}, 1, NULL},
    {{0x47dc3232u, 0x64bf203au}, 131072u, "Get Delta Time", {{0}}, 0, NULL},
    {{0x46f71e13u, 0x13d26f61u}, 65536u, "Get Highest", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_READ, true, NULL, NULL, false}}, 1, NULL},
    {{0x49064205u, 0x10e72f7au}, 65536u, "Get Key Row", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_READ, true, NULL, NULL, false}}, 1, NULL},
    {{0x085207ebu, 0x584950d8u}, 65536u, "Get Nearest In Group", {{NMF_DOMAIN_GROUP, NMF_EFFECT_READ, false, "Group", NULL, false}, {NMF_DOMAIN_TRANSFORM, NMF_EFFECT_READ, false, NULL, NULL, false}}, 2, NULL},
    {{0x1c8e61d1u, 0x32723c6fu}, 65536u, "Get Profiler Values", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x33b77f41u, 0x07b95c45u}, 65536u, "Get Row", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_READ, true, NULL, NULL, false}}, 1, NULL},
    {{0x47082a75u, 0x112b7c1bu}, 65536u, "Get Sound Spectrum", {{0}}, 0, NULL},
    {{0x10b16051u, 0x26173b39u}, 65536u, "Get SubString", {{0}}, 0, NULL},
    {{0x6050252fu, 0x3aa82d40u}, 65536u, "Group Iterator", {{NMF_DOMAIN_GROUP, NMF_EFFECT_READ, false, "Group", NULL, false}}, 1, NULL},
    {{0x25b54079u, 0x6ff90545u}, 65536u, "Has Attribute", {{NMF_DOMAIN_SCENE, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x31d97d82u, 0x78d54d98u}, 65536u, "Hide", {{NMF_DOMAIN_VISIBILITY, NMF_EFFECT_WRITE, true, NULL, "Hierarchy", true}}, 1, NULL},
    {{0x15151652u, 0xaeefffd5u}, 65536u, "Identity", {{0}}, 0, NULL},
    {{0x693e7e4bu, 0x100104c4u}, 65536u, "Input String", {{NMF_DOMAIN_INPUT, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x05cb7802u, 0x04a64a58u}, 65536u, "Insert Column", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_STRUCTURE, true, NULL, NULL, false}}, 1, NULL},
    {{0x35503950u, 0x2dde7a65u}, 65536u, "Interpolator", {{0}}, 0, NULL},
    {{0x198f0af9u, 0x0268249fu}, 65536u, "Iterator", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_READ, true, NULL, NULL, false}}, 1, NULL},
    {{0x6bec4be6u, 0x12d64c7cu}, 65536u, "Iterator If", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_READ, true, NULL, NULL, false}}, 1, NULL},
    {{0x1af2274bu, 0x6b8c1524u}, 65536u, "Key Event", {{NMF_DOMAIN_INPUT, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, "Off"},
    {{0x016d010bu, 0x017d010bu}, 65536u, "Key Waiter", {{NMF_DOMAIN_INPUT, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0xfff45680u, 0xaa512a39u}, 65541u, "Linear Progression", {{0}}, 0, NULL},
    {{0x391555d6u, 0x42f2500eu}, 65536u, "Load String", {{NMF_DOMAIN_DATABASE, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x26843971u, 0x86249317u}, 65536u, "Look At", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, "Hierarchy", false}}, 1, NULL},
    {{0x55bc3115u, 0x1dfe1e40u}, 65536u, "Mini Calculator", {{0}}, 0, NULL},
    {{0x014d010bu, 0x015d010bu}, 65536u, "Mouse Waiter", {{NMF_DOMAIN_INPUT, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x798e26a9u, 0x34e4169eu}, 65536u, "Movie Load", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x778d16d4u, 0x1dd60060u}, 65536u, "Movie Player", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x302561c4u, 0x0d282980u}, 65536u, "Nop", {{0}}, 0, NULL},
    {{0x3f6b0ac7u, 0x47d20f78u}, 131072u, "Object Copy", {{NMF_DOMAIN_SCENE, NMF_EFFECT_STRUCTURE, false, NULL, NULL, false}}, 1, NULL},
    {{0x271538e6u, 0x2fae49acu}, 65536u, "Object Create", {{NMF_DOMAIN_SCENE, NMF_EFFECT_STRUCTURE, false, NULL, NULL, false}}, 1, NULL},
    {{0x74120dedu, 0x76524673u}, 131072u, "Object Delete", {{NMF_DOMAIN_SCENE, NMF_EFFECT_STRUCTURE, false, NULL, NULL, false}}, 1, NULL},
    {{0x7bd977d7u, 0x26396c0cu}, 65536u, "Object Load", {{NMF_DOMAIN_SCENE, NMF_EFFECT_STRUCTURE, false, NULL, NULL, false}}, 1, NULL},
    {{0x6bc1494cu, 0x0c816ad3u}, 65536u, "Objects With Attribute Iterator", {{NMF_DOMAIN_SCENE, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x2d5d6d01u, 0x6a353eb0u}, 131072u, "Op", {{0}}, 0, NULL},
    {{0x6a5f17afu, 0x63480864u}, 65536u, "Panning Control", {{NMF_DOMAIN_AUDIO, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x63eb2b0cu, 0x27e2767eu}, 65536u, "Parameter Selector", {{0}}, 0, NULL},
    {{0x448e54ceu, 0x75a655c5u}, 65536u, "Per Second", {{0}}, 0, NULL},
    {{0x7522370eu, 0x37ec15ecu}, 65536u, "Physicalize", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x0c7e39bbu, 0x16db20d5u}, 65536u, "Physics Impulse", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x38b851b5u, 0x72ca74acu}, 65536u, "Physics WakeUp", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x7435488du, 0x201d1188u}, 65537u, "PhysicsCollDetection", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x199e4cf1u, 0x545a78feu}, 65537u, "PhysicsContinuousContact", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x7b7c731eu, 0x175b27a3u}, 65536u, "Pitch Control", {{NMF_DOMAIN_AUDIO, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x00cd320bu, 0x32ed010bu}, 65536u, "Planar Filter", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x49957bfeu, 0x0ff27ffcu}, 65536u, "PlanarParticleSystem", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x64221225u, 0x769a143fu}, 65536u, "Play Animation 3D Entity", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x1c9236e1u, 0x42f40996u}, 65536u, "Play Global Animation", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x00283a35u, 0x38ef6b48u}, 65536u, "Play Sound Instance", {{NMF_DOMAIN_AUDIO, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x506b40f7u, 0x30852e46u}, 65536u, "Point Particle System", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x676776d0u, 0x20d457bdu}, 65536u, "Position On Curve", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, "Hierarchy", false}}, 1, NULL},
    {{0x0c622386u, 0x1c3054f7u}, 65536u, "Random", {{NMF_DOMAIN_RANDOM, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x79d72fdeu, 0x2e9d0912u}, 65536u, "Random Switch", {{NMF_DOMAIN_RANDOM, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x671e4a87u, 0x383b2912u}, 65536u, "Ray Intersection", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x6b6340c4u, 0x61e94a41u}, 65536u, "Remove Attribute", {{NMF_DOMAIN_SCENE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x3f377888u, 0x128a7767u}, 65536u, "Remove Column", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_STRUCTURE, true, NULL, NULL, false}}, 1, NULL},
    {{0x0f8334eau, 0x279a40cdu}, 65536u, "Remove Key Row", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_STRUCTURE, true, NULL, NULL, false}}, 1, NULL},
    {{0x1fa57136u, 0x14310857u}, 65536u, "Remove Row", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_STRUCTURE, true, NULL, NULL, false}}, 1, NULL},
    {{0x57865622u, 0x662d2feeu}, 65536u, "Remove Row If", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_STRUCTURE, true, NULL, NULL, false}}, 1, NULL},
    {{0x766e4e44u, 0x4fac6d52u}, 65536u, "Restore IC", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0xffffffeeu, 0xeeffffffu}, 65536u, "Rotate", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, "Hierarchy", false}}, 1, NULL},
    {{0x78863443u, 0x45af59b6u}, 65536u, "Row Search", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_READ, true, NULL, NULL, false}}, 1, NULL},
    {{0x41236987u, 0xa54a87a6u}, 65536u, "Scale", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, "Hierarchy", false}}, 1, NULL},
    {{0x4afa2f11u, 0x034872e2u}, 65536u, "Scan String", {{0}}, 0, NULL},
    {{0xa20e8d5bu, 0xdf002150u}, 65536u, "Send Message", {{NMF_DOMAIN_MESSAGE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x5f906952u, 0x6df11649u}, 131072u, "Send Message To Group", {{NMF_DOMAIN_MESSAGE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x42530844u, 0x257b6053u}, 131072u, "Sequencer", {{0}}, 0, NULL},
    {{0x3f7e5bffu, 0x02326a71u}, 65536u, "Set 2D Material", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x1cb5661eu, 0x5b5d3fdau}, 65536u, "Set Alpha Test", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x368f0ab1u, 0x2d8957e4u}, 65536u, "Set As Active Camera", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x373040f2u, 0x05e01b34u}, 65536u, "Set Attribute", {{NMF_DOMAIN_SCENE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0xf5faaaaau, 0xfdd5bd00u}, 65536u, "Set Background Color", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x2f572a66u, 0x6a9a0088u}, 65536u, "Set Blend Modes", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x30ed1c6du, 0x4a3b7067u}, 65536u, "Set Cell", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x652316a2u, 0x01aa09a9u}, 65536u, "Set Clipping Planes", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x6e800755u, 0x57b64acbu}, 131072u, "Set Component", {{0}}, 0, NULL},
    {{0xaaaa213au, 0xeaa8d52au}, 65536u, "Set Current Slot", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0xe1e1e1e1u, 0x1e1e1e1eu}, 131072u, "Set Diffuse", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0xd1d1d1d1u, 0x30303030u}, 65536u, "Set Emissive", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x0c4966d8u, 0x6c0c6d14u}, 65536u, "Set Euler Orientation", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, "Hierarchy", false}}, 1, NULL},
    {{0x151aaaaau, 0xffd5bdbcu}, 131072u, "Set Fog", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0xdacfbd61u, 0x7a6e65e7u}, 65536u, "Set Font Properties", {{NMF_DOMAIN_UI, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x32115590u, 0x78951230u}, 65536u, "Set Light Color", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x1144022fu, 0x68fd055cu}, 65536u, "Set Material Z Buffer", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x3ebe40f2u, 0x3fa41377u}, 65536u, "Set MipMap Level", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x9d9d9d98u, 0x7e7a7f75u}, 65536u, "Set Parent", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x5e624f0au, 0x35160450u}, 65537u, "Set Physics Ball Joint", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x72af347cu, 0x03da71e1u}, 65536u, "Set Physics Globals", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x41cd3653u, 0x0de60c1du}, 65537u, "Set Physics Hinge", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x2973360eu, 0x23d31aa7u}, 65537u, "Set Physics Slider", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x24a06a3au, 0x07100fceu}, 65537u, "Set Physics Spring", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0xe456e78au, 0x456789aau}, 65536u, "Set Position", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, "Hierarchy", false}}, 1, NULL},
    {{0x60415d44u, 0x0d0174eau}, 65536u, "Set Prelit Color", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x62e87901u, 0x2df007ddu}, 65536u, "Set Row", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0xeb123eb5u, 0x5be321beu}, 65536u, "Set Texture", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0xaa4aa6f0u, 0xddefdef4u}, 65536u, "Set World Matrix", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, "Hierarchy", false}}, 1, NULL},
    {{0x56e20c57u, 0x0b926068u}, 65536u, "SetPhysicsForce", {{NMF_DOMAIN_PHYSICS, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0xa85a213au, 0xef78d52au}, 65536u, "Show", {{NMF_DOMAIN_VISIBILITY, NMF_EFFECT_WRITE, true, NULL, "Hierarchy", true}}, 1, NULL},
    {{0x16f6368fu, 0x506b60fcu}, 65536u, "Show Mouse Cursor", {{NMF_DOMAIN_UI, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x6f623e68u, 0x62bb5a98u}, 65536u, "Sort Rows", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_STRUCTURE, true, NULL, NULL, false}}, 1, NULL},
    {{0x02bc537cu, 0x147c22e0u}, 65536u, "Sound Load", {{NMF_DOMAIN_AUDIO, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x67c88f47u, 0x8880721eu}, 65536u, "SphericalParticleSystem", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x5fb70201u, 0x65595af3u}, 65536u, "Statistics", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x1f0b52bfu, 0x4c3342ddu}, 131072u, "Streaming Event", {{0}}, 0, NULL},
    {{0x1bb23f1du, 0x17ff14b9u}, 65536u, "Switch On Message", {{NMF_DOMAIN_MESSAGE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x4c42aaceu, 0x1da45635u}, 65536u, "Switch On Parameter", {{0}}, 0, NULL},
    {{0x38b84d97u, 0x13932f28u}, 65536u, "TT Change ScreenMode", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x78041c90u, 0x16de3cdeu}, 65536u, "TT ChildrenIterator", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_READ, true, NULL, NULL, false}}, 1, NULL},
    {{0x18f96977u, 0x18e20f83u}, 65536u, "TT ConvertPixel-Homogen", {{0}}, 0, NULL},
    {{0x69e34443u, 0x459f23dbu}, 65536u, "TT ConvertTimeToString", {{0}}, 0, NULL},
    {{0x5bc50af4u, 0x41e92536u}, 65536u, "TT Exit to System", {{NMF_DOMAIN_CONSOLE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x36106bd9u, 0x51813906u}, 65536u, "TT Extra", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x4c6513e9u, 0x20e11177u}, 65536u, "TT GetEnvironmentVariable", {{0}}, 0, NULL},
    {{0x3b826e04u, 0x6e764285u}, 65536u, "TT GetMemoryStatus", {{0}}, 0, NULL},
    {{0x52fd6294u, 0x612f51a5u}, 65536u, "TT InputString", {{NMF_DOMAIN_INPUT, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x62d00456u, 0x30eb4245u}, 65536u, "TT List Driver", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_STRUCTURE, false, "Driver List", NULL, false}}, 1, NULL},
    {{0x4e7a0194u, 0x040328fdu}, 65536u, "TT List ScreenModes", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_STRUCTURE, false, "Return: Modes", NULL, false}}, 1, NULL},
    {{0x05441494u, 0x38ac7789u}, 65536u, "TT Load Database", {{NMF_DOMAIN_DATABASE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x3d4861f8u, 0x2861703du}, 65536u, "TT LookAt", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, "Hierarchy", false}}, 1, NULL},
    {{0x4c94621du, 0x24fe2cf3u}, 65536u, "TT OperationSystem", {{0}}, 0, NULL},
    {{0x0694658du, 0x7ffd236fu}, 65536u, "TT Player Active", {{NMF_DOMAIN_INPUT, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x38571b61u, 0x64cd2174u}, 65536u, "TT ProximityVolumeControl", {{NMF_DOMAIN_AUDIO, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x14d325d1u, 0x6748654eu}, 65536u, "TT PushButton2", {{NMF_DOMAIN_INPUT, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, "Off"},
    {{0x348773dcu, 0x19ae6322u}, 65536u, "TT Register Array", {{NMF_DOMAIN_DATABASE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x7e0f2f58u, 0x232d3109u}, 65536u, "TT Restore IC", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, "Hierarchy?", false}}, 1, NULL},
    {{0x5d303e9du, 0x552c0af2u}, 65536u, "TT Save Database", {{NMF_DOMAIN_DATABASE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x30362f34u, 0x1935316fu}, 65536u, "TT Save IC", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, "Hierarchy?", false}}, 1, NULL},
    {{0x2a2a63cau, 0x00826175u}, 65536u, "TT Scaleable Proximity", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, "Off"},
    {{0x1436624fu, 0x34e1290au}, 65536u, "TT Set Database Properties", {{NMF_DOMAIN_DATABASE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x0fd4755fu, 0x7de22dc8u}, 65536u, "TT Set Dynamic Position", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x3c392558u, 0x419d2680u}, 65536u, "TT Set_2DSprite", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x7f0517c2u, 0x52cc76bbu}, 65536u, "TT Simple Shadow", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x36691920u, 0x3b261630u}, 65536u, "TT Sky", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x51bd5521u, 0x672c67bfu}, 65536u, "TT SpeedOMeter", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x325d722du, 0x3d9e16e9u}, 65536u, "TT_Chrono", {{NMF_DOMAIN_SCENE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x750f20fcu, 0x3741186du}, 65536u, "TT_Counter", {{0}}, 0, NULL},
    {{0x260e4eb0u, 0x0e256b90u}, 65536u, "TT_CreateFontEx", {{NMF_DOMAIN_UI, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x4a446c43u, 0x66fa2375u}, 65536u, "TT_Debug", {{NMF_DOMAIN_CONSOLE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x3d00718fu, 0x2c8b33a2u}, 65536u, "TT_DebugON", {{NMF_DOMAIN_CONSOLE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x734f73b4u, 0x01fc79acu}, 65536u, "TT_FlushTextures", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x556e6df3u, 0x24207d37u}, 65536u, "TT_GetCurrentDirectory", {{0}}, 0, NULL},
    {{0x30fa6a70u, 0x3b3f728au}, 65536u, "TT_GetSoundProperties", {{NMF_DOMAIN_AUDIO, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x3e715746u, 0x45ce3b5au}, 65536u, "TT_GetTime", {{NMF_DOMAIN_SCENE, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x2ffb3ef0u, 0x21807ae3u}, 65536u, "TT_Key Waiter", {{NMF_DOMAIN_INPUT, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x09b335b3u, 0x12d17cdcu}, 65536u, "TT_LinearVolume", {{NMF_DOMAIN_AUDIO, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x416b4f0eu, 0x192d339au}, 65536u, "TT_PreloadTextures", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x460044b5u, 0x6e927b66u}, 65536u, "TT_ReadRegistry", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_WRITE, false, "Destination-Array", NULL, false}}, 1, NULL},
    {{0x7e212b2fu, 0x24db67c6u}, 65536u, "TT_ReflectionMapping", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x524a6bcbu, 0x66f67774u}, 65536u, "TT_ReplacePath", {{NMF_DOMAIN_CONSOLE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x38c34dabu, 0x5dd03bdfu}, 65536u, "TT_SetMipMapping", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x5ae74e2fu, 0x799c49b5u}, 65536u, "TT_SplitString", {{0}}, 0, NULL},
    {{0x7c663b40u, 0x2f4b347eu}, 65536u, "TT_TextureInfo", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_READ, false, NULL, NULL, false}}, 1, NULL},
    {{0x009c1208u, 0x3a8d779eu}, 65536u, "TT_TextureSine", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x569d2cc2u, 0x3bcb01b9u}, 65536u, "TT_TimedependentPointParticlesystem", {{NMF_DOMAIN_RENDER, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x6ac67901u, 0x7d2a6059u}, 65536u, "TT_Timer", {{NMF_DOMAIN_SCENE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x17d66d26u, 0x726b7decu}, 65536u, "Test", {{0}}, 0, NULL},
    {{0x4e6c6da8u, 0x636904fcu}, 65536u, "Test Cell", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_READ, true, NULL, NULL, false}}, 1, NULL},
    {{0xf22d010au, 0xf2cd010au}, 131072u, "Text Display", {{NMF_DOMAIN_UI, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0x00e85ab1u, 0x312a731cu}, 65536u, "Texture Load", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0xf11d010au, 0xfb1d010au}, 65536u, "Texture Scroller", {{NMF_DOMAIN_MATERIAL, NMF_EFFECT_WRITE, true, NULL, NULL, false}}, 1, NULL},
    {{0x655e6af4u, 0x08c0596fu}, 65536u, "Threshold", {{0}}, 0, NULL},
    {{0x060a0f8cu, 0x09203b5fu}, 65536u, "Time Settings", {{NMF_DOMAIN_CONSOLE, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0xa2a5a63au, 0xe4e7e8e5u}, 65541u, "Timer", {{0}}, 0, NULL},
    {{0x000d000du, 0x000d000du}, 65536u, "Translate", {{NMF_DOMAIN_TRANSFORM, NMF_EFFECT_WRITE, true, NULL, "Hierarchy", false}}, 1, NULL},
    {{0x534377deu, 0x75fd478au}, 65536u, "Value Count", {{NMF_DOMAIN_ARRAY, NMF_EFFECT_READ, true, NULL, NULL, false}}, 1, NULL},
    {{0x33613f21u, 0x776b185bu}, 65536u, "Volume Control", {{NMF_DOMAIN_AUDIO, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
    {{0xc044a999u, 0xfdfefaf7u}, 65536u, "Wait For All", {{0}}, 0, NULL},
    {{0x4587ffeeu, 0x4587ffddu}, 65536u, "Wait Message", {{0}}, 0, NULL},
    {{0x5bde0e45u, 0x2e2107d5u}, 65536u, "Wave Player", {{NMF_DOMAIN_AUDIO, NMF_EFFECT_WRITE, false, NULL, NULL, false}}, 1, NULL},
};

const nmf_block_effect_spec_t *nmf_block_effect_find(nmf_guid_t guid, uint32_t version,
                                                     bool check_version, nmf_text_t fallback_name)
{
    const size_t n = sizeof(audited_effects) / sizeof(*audited_effects);
    if (guid.d1 || guid.d2) {
        for (size_t i = 0; i < n; i++)
            if (nmf_guid_equal(audited_effects[i].guid, guid))
                return !check_version || audited_effects[i].version == version ? &audited_effects[i] : NULL;
        return NULL;
    }
    if (!fallback_name.data || !fallback_name.size)
        return NULL;
    for (size_t i = 0; i < n; i++)
        if (nmf_text_is(fallback_name, audited_effects[i].name))
            return &audited_effects[i];
    return NULL;
}
