#ifndef NMF_CORE_H
#define NMF_CORE_H

/* The core of NeMoFlow (nmf::core): the language, checked behaviors, the
 * blocks programs declare, their step form, reference execution and native
 * synthesis. It depends on no host. Each part has a header of its own; this
 * one includes them all. */
#include "common.h"
#include "syntax.h"
#include "behavior.h"
#include "semantics.h"
#include "block.h"
#include "steps.h"
#include "interpreter.h"
#include "effects.h"
#include "native.h"
#include "library.h"
#include "export.h"

#endif
