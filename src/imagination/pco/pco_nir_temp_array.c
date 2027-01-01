/*
 * Copyright © 2026 FreeSilicon Contributors
 *
 * SPDX-License-Identifier: MIT
 */

/**
 * \file pco_nir_temp_array.c
 *
 * \brief Keeps small indexed arrays in a fixed range of Volcanic temps.
 */

#include "hwdef/volcanic_hw_defs.h"
#include "nir/nir.h"
#include "nir/nir_builder.h"
#include "nir/nir_deref.h"
#include "nir/nir_range_analysis.h"
#include "pco_internal.h"
#include "util/bitscan.h"
#include "util/bitset.h"
#include "util/u_dynarray.h"

/* A single select handles shorter arrays. */
#define MIN_ELEMS 3U
/* Up to this size, selecting from constants once is as cheap as storing them. */
#define MAX_SELECT_TABLE 8U
#define MAX_DWORDS PCO_TEMP_ARRAY_MAX_DWORDS
/* Temps the rest of a shader needs to compile well. */
#define MIN_FREE_TEMPS 32U

struct temp_array {
   nir_variable *var;
   unsigned base;
   unsigned size;
   /* Instructions between which the array may hold a value. */
   unsigned start;
   unsigned end;
   bool in_loop;
};

static void dword_size_align(const struct glsl_type *type, unsigned *size, unsigned *align)
{
   const struct glsl_type *elem = glsl_without_array(type);
   *size = glsl_get_components(elem) *
           (glsl_type_is_array(type) ? glsl_get_aoa_size(type) : 1U);
   *align = 1U;
}

static unsigned array_dwords(const struct glsl_type *type)
{
   const struct glsl_type *elem = glsl_without_array(type);
   if (!(glsl_type_is_vector_or_scalar(elem) || glsl_type_is_matrix(elem)) ||
       glsl_type_is_boolean(elem) || glsl_get_bit_size(elem) != 32U)
      return 0U;
   return glsl_get_aoa_size(type) * glsl_get_components(elem);
}

static nir_loop *outermost_loop(nir_block *block)
{
   nir_loop *loop = NULL;
   for (nir_cf_node *node = block->cf_node.parent; node; node = node->parent) {
      if (node->type == nir_cf_node_loop)
         loop = nir_cf_node_as_loop(node);
   }
   return loop;
}

/* In a loop, a value may be from the last iteration. */
static void add_live_range(struct temp_array *array, nir_instr *instr)
{
   nir_loop *loop = outermost_loop(instr->block);
   array->in_loop |= loop != NULL;
   array->start = MIN2(array->start, loop ? nir_loop_first_block(loop)->start_ip
                                          : instr->index);
   array->end = MAX2(array->end, loop ? nir_loop_last_block(loop)->end_ip
                                      : instr->index);
}

/* Only whole-element loads and stores, at least one of them indexed. */
static bool can_lower_uses(nir_function_impl *impl, struct temp_array *array)
{
   nir_variable *var = array->var;
   bool indexed = false;

   nir_foreach_block (block, impl) {
      nir_foreach_instr (instr, block) {
         if (instr->type != nir_instr_type_deref)
            continue;
         nir_deref_instr *deref = nir_instr_as_deref(instr);
         if (nir_deref_instr_get_variable(deref) != var)
            continue;
         if (deref->deref_type != nir_deref_type_var &&
             deref->deref_type != nir_deref_type_array)
            return false;
         if (deref->deref_type == nir_deref_type_array) {
            if (!glsl_type_is_array_or_matrix(nir_deref_instr_parent(deref)->type))
               return false;
            indexed |= !nir_src_is_const(deref->arr.index);
         }

         nir_foreach_use_including_if (use, &deref->def) {
            if (nir_src_is_if(use))
               return false;
            nir_instr *user = nir_src_use_instr(use);
            if (user->type == nir_instr_type_deref)
               continue;
            if (user->type != nir_instr_type_intrinsic)
               return false;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(user);
            if ((intr->intrinsic != nir_intrinsic_load_deref &&
                 intr->intrinsic != nir_intrinsic_store_deref) ||
                use != &intr->src[0] || !glsl_type_is_vector_or_scalar(deref->type))
               return false;
            add_live_range(array, user);
         }
      }
   }
   return indexed;
}

/* Undefined indices may not reach the registers of anything else. */
static nir_def *clamp_offset(nir_builder *b, struct hash_table *range_ht,
                             nir_def *offset, unsigned max)
{
   if (nir_unsigned_upper_bound(b->shader, range_ht, nir_get_scalar(offset, 0)) <= max)
      return offset;
   return nir_umin_imm(b, offset, max);
}

static void lower_access(nir_builder *b, nir_intrinsic_instr *intr,
                         const struct temp_array *array, struct hash_table *range_ht)
{
   nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
   const unsigned comps = glsl_get_components(deref->type);

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *offset = clamp_offset(b, range_ht,
                                  nir_build_deref_offset(b, deref, dword_size_align),
                                  array->size - comps);

   if (intr->intrinsic == nir_intrinsic_load_deref) {
      nir_def_replace(&intr->def,
                      nir_load_temp_array_pco(b, comps, offset, .base = array->base,
                                              .range = array->size));
      return;
   }

   nir_alu_instr *alu = nir_src_as_alu(intr->src[1]);
   const bool scalar = nir_def_is_const(offset) &&
                       (nir_src_is_const(intr->src[1]) || (alu && nir_op_is_vec(alu->op)));
   unsigned mask = nir_intrinsic_write_mask(intr);
   while (mask) {
      int first, count;
      u_bit_scan_consecutive_range(&mask, &first, &count);
      /* These can be computed in place. */
      if (scalar && count > 1) {
         mask |= BITFIELD_RANGE(first + 1, count - 1);
         count = 1;
      }
      nir_store_temp_array_pco(b,
                               nir_channels(b, intr->src[1].ssa,
                                            BITFIELD_RANGE(first, count)),
                               nir_iadd_imm(b, offset, first), .base = array->base,
                               .range = array->size);
   }
   nir_instr_remove(&intr->instr);
}

static int compare_start(const void *a, const void *b)
{
   const struct temp_array *x = a, *y = b;
   return x->start < y->start ? -1 : x->start > y->start;
}

/* Lowest range that no array holding values at the same time uses. */
static unsigned find_base(const struct temp_array *arrays, unsigned count,
                          const struct temp_array *array, unsigned first)
{
   unsigned base = first;
   bool moved;
   do {
      moved = false;
      for (unsigned i = 0; i < count; i++) {
         if (arrays[i].size && arrays[i].end >= array->start &&
             base < arrays[i].base + arrays[i].size &&
             arrays[i].base < base + array->size) {
            base = arrays[i].base + arrays[i].size;
            moved = true;
         }
      }
   } while (moved);
   return base;
}

static bool is_temp_array_access(const nir_instr *instr)
{
   if (instr->type != nir_instr_type_intrinsic)
      return false;
   const nir_intrinsic_op op = nir_instr_as_intrinsic(instr)->intrinsic;
   return op == nir_intrinsic_load_temp_array_pco ||
          op == nir_intrinsic_store_temp_array_pco;
}

unsigned pco_nir_temp_array_dwords(nir_shader *shader)
{
   unsigned dwords = 0U;
   nir_foreach_function_impl (impl, shader) {
      nir_foreach_block (block, impl) {
         nir_foreach_instr (instr, block) {
            if (!is_temp_array_access(instr))
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            dwords = MAX2(dwords, nir_intrinsic_base(intr) + nir_intrinsic_range(intr));
         }
      }
   }
   return dwords;
}

static bool is_store_to(nir_instr *instr, nir_variable *var)
{
   return instr->type == nir_instr_type_intrinsic &&
          nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_store_deref &&
          nir_intrinsic_get_var(nir_instr_as_intrinsic(instr), 0) == var;
}

/* Returns the block that fills an array of constants, or NULL. */
static nir_block *table_block(nir_function_impl *impl, nir_variable *var)
{
   nir_block *store_block = NULL;
   BITSET_DECLARE(stored, MAX_DWORDS) = { 0 };

   nir_foreach_block (block, impl) {
      nir_foreach_instr (instr, block) {
         if (!is_store_to(instr, var))
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
         if (deref->deref_type != nir_deref_type_array ||
             nir_deref_instr_parent(deref)->deref_type != nir_deref_type_var ||
             !nir_src_is_const(deref->arr.index) || !nir_src_is_const(intr->src[1]) ||
             (store_block && store_block != block))
            return NULL;

         const uint64_t index = nir_src_as_uint(deref->arr.index);
         if (index >= MAX_DWORDS || BITSET_TEST(stored, index))
            return NULL;
         BITSET_SET(stored, index);
         store_block = block;
      }
   }
   return store_block;
}

/* Fill a table before a loop, not in each iteration. */
static bool hoist_table_stores(nir_function_impl *impl, nir_variable *var,
                               nir_block *store_block)
{
   nir_loop *loop = outermost_loop(store_block);
   if (!loop)
      return false;

   nir_builder b = nir_builder_at(nir_before_cf_node(&loop->cf_node));
   nir_foreach_instr_safe (instr, store_block) {
      if (!is_store_to(instr, var))
         continue;

      nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
      nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
      nir_def *imm = nir_build_imm(&b, nir_src_num_components(intr->src[1]),
                                   nir_src_bit_size(intr->src[1]),
                                   nir_src_as_const_value(intr->src[1]));
      nir_store_deref(&b,
                      nir_build_deref_array_imm(&b, nir_build_deref_var(&b, var),
                                                nir_src_as_uint(deref->arr.index)),
                      imm, nir_intrinsic_write_mask(intr));
      nir_instr_remove(instr);
   }
   return true;
}

bool pco_nir_lower_temp_arrays(nir_shader *shader)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(shader);

   nir_foreach_function_temp_variable (var, impl) {
      if (!glsl_type_is_array(var->type) || var->constant_initializer ||
          !array_dwords(var->type))
         continue;
      nir_block *block = table_block(impl, var);
      if (block && hoist_table_stores(impl, var, block))
         nir_progress(true, impl, nir_metadata_control_flow);
   }

   void *mem_ctx = ralloc_context(NULL);
   struct util_dynarray arrays;
   util_dynarray_init(&arrays, mem_ctx);

   nir_metadata_require(impl, nir_metadata_instr_index);
   nir_foreach_function_temp_variable (var, impl) {
      if (!glsl_type_is_array(var->type) || var->constant_initializer ||
          glsl_get_aoa_size(var->type) < MIN_ELEMS)
         continue;

      struct temp_array array = {
         .var = var,
         .size = array_dwords(var->type),
         .start = UINT32_MAX,
      };
      if (!array.size || array.size > MAX_DWORDS || !can_lower_uses(impl, &array) ||
          (!array.in_loop && glsl_get_aoa_size(var->type) <= MAX_SELECT_TABLE &&
           table_block(impl, var)))
         continue;
      util_dynarray_append_typed(&arrays, struct temp_array, array);
   }

   struct temp_array *list = util_dynarray_begin(&arrays);
   const unsigned count = util_dynarray_num_elements(&arrays, struct temp_array);
   if (count > 1U)
      qsort(list, count, sizeof(*list), compare_start);

   /* The shader may contain another one that already went through here. */
   const unsigned first = pco_nir_temp_array_dwords(shader);
   struct hash_table *vars = _mesa_pointer_hash_table_create(mem_ctx);
   for (unsigned i = 0; i < count; i++) {
      list[i].base = find_base(list, i, &list[i], first);
      if (list[i].base + list[i].size > MAX_DWORDS)
         list[i].size = 0U;
      else
         _mesa_hash_table_insert(vars, list[i].var, &list[i]);
   }

   const bool progress = _mesa_hash_table_num_entries(vars) != 0U;
   if (progress) {
      struct hash_table *range_ht = _mesa_pointer_hash_table_create(mem_ctx);
      nir_builder b = nir_builder_create(impl);
      nir_foreach_block (block, impl) {
         nir_foreach_instr_safe (instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_deref &&
                intr->intrinsic != nir_intrinsic_store_deref)
               continue;
            nir_variable *var = nir_intrinsic_get_var(intr, 0);
            struct hash_entry *entry = var ? _mesa_hash_table_search(vars, var) : NULL;
            if (entry)
               lower_access(&b, intr, entry->data, range_ht);
         }
      }
      nir_remove_dead_derefs_impl(impl);
      hash_table_foreach (vars, entry)
         exec_node_remove(&((nir_variable *)entry->key)->node);
   }

   ralloc_free(mem_ctx);
   return nir_progress(progress, impl, nir_metadata_control_flow);
}

/* Turn arrays back into variables. Without an indexed access left there is no
 * need for fixed temps, and the rest may leave too few of max_temps.
 */
bool pco_nir_limit_temp_arrays(nir_shader *shader, unsigned max_temps)
{
   const unsigned dwords = pco_nir_temp_array_dwords(shader);
   if (!dwords)
      return false;

   const bool all = dwords + MIN_FREE_TEMPS > max_temps;
   nir_function_impl *impl = nir_shader_get_entrypoint(shader);
   struct hash_table *vars = _mesa_hash_table_create_u32_keys(NULL);

   /* An array is identified by its range. */
#define ARRAY_KEY(intr) \
   ((void *)(uintptr_t)(nir_intrinsic_base(intr) << 16 | nir_intrinsic_range(intr)))

   nir_foreach_block (block, impl) {
      nir_foreach_instr (instr, block) {
         if (!is_temp_array_access(instr))
            continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         const bool load = intr->intrinsic == nir_intrinsic_load_temp_array_pco;
         struct hash_entry *entry = _mesa_hash_table_search(vars, ARRAY_KEY(intr));
         if (!entry)
            entry = _mesa_hash_table_insert(vars, ARRAY_KEY(intr), (void *)true);
         if (!all && !nir_src_is_const(intr->src[load ? 0 : 1]))
            entry->data = NULL;
      }
   }

   bool progress = false;
   hash_table_foreach (vars, entry) {
      if (!entry->data)
         continue;
      const unsigned size = (uintptr_t)entry->key & 0xffffU;
      entry->data = nir_local_variable_create(
         impl, glsl_array_type(glsl_uint_type(), size, 0), "temp_array");
      progress = true;
   }

   nir_builder b = nir_builder_create(impl);
   nir_foreach_block (block, impl) {
      nir_foreach_instr_safe (instr, block) {
         if (!progress || !is_temp_array_access(instr))
            continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         nir_variable *var = _mesa_hash_table_search(vars, ARRAY_KEY(intr))->data;
         if (!var)
            continue;
         const bool load = intr->intrinsic == nir_intrinsic_load_temp_array_pco;
         nir_def *comps[NIR_MAX_VEC_COMPONENTS];
         const unsigned count = load ? intr->def.num_components
                                     : nir_src_num_components(intr->src[0]);

         b.cursor = nir_before_instr(instr);
         for (unsigned c = 0; c < count; c++) {
            nir_def *index = nir_iadd_imm(&b, intr->src[load ? 0 : 1].ssa, c);
            nir_deref_instr *deref =
               nir_build_deref_array(&b, nir_build_deref_var(&b, var), index);
            if (load)
               comps[c] = nir_load_deref(&b, deref);
            else
               nir_store_deref(&b, deref, nir_channel(&b, intr->src[0].ssa, c), 1);
         }
         if (load)
            nir_def_replace(&intr->def, nir_vec(&b, comps, count));
         else
            nir_instr_remove(instr);
      }
   }
#undef ARRAY_KEY

   ralloc_free(vars);
   return nir_progress(progress, impl, nir_metadata_control_flow);
}

static bool interleave_scratch(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   const bool load = intr->intrinsic == nir_intrinsic_load_scratch;
   if (!load && intr->intrinsic != nir_intrinsic_store_scratch)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *value = load ? &intr->def : intr->src[0].ssa;
   const unsigned bits = value->bit_size;
   const unsigned dwords = bits == 64U ? 2U : 1U;
   nir_def *offset = nir_imul_imm(b, intr->src[load ? 0 : 1].ssa,
                                  VOLCANIC_MAX_INSTANCES_PER_TASK);
   nir_def *comps[NIR_MAX_VEC_COMPONENTS];

   for (unsigned c = 0U; c < value->num_components; c++) {
      if (!load && !(nir_intrinsic_write_mask(intr) & BITFIELD_BIT(c)))
         continue;
      nir_def *comp = load ? NULL : nir_channel(b, value, c);
      nir_def *words[2];
      for (unsigned w = 0U; w < dwords; w++) {
         nir_def *addr =
            nir_iadd_imm(b, offset,
                         (c * dwords + w) * 4U * VOLCANIC_MAX_INSTANCES_PER_TASK);
         if (load) {
            words[w] = nir_load_scratch(b, 1, 32, addr, .align_mul = 4U);
         } else {
            nir_def *word = dwords == 2U ? nir_unpack_64_2x32_split_x(b, comp)
                                         : nir_u2u32(b, comp);
            if (w)
               word = nir_unpack_64_2x32_split_y(b, comp);
            nir_store_scratch(b, word, addr, .align_mul = 4U);
         }
      }
      if (load)
         comps[c] = dwords == 2U ? nir_pack_64_2x32_split(b, words[0], words[1])
                                 : nir_u2uN(b, words[0], bits);
   }

   if (load)
      nir_def_replace(value, nir_vec(b, comps, value->num_components));
   else
      nir_instr_remove(&intr->instr);
   return true;
}

/* Store a dword of all instances in a task contiguously, like spilled registers,
 * see emit_spill_addr_setup(). Smaller types get a dword as well, which is how
 * glsl_get_word_size_align_bytes() lays them out.
 */
bool pco_nir_interleave_scratch(nir_shader *shader)
{
   return nir_shader_intrinsics_pass(shader, interleave_scratch,
                                     nir_metadata_control_flow, NULL);
}
