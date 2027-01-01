/*
 * Copyright © 2025 Imagination Technologies Ltd.
 *
 * SPDX-License-Identifier: MIT
 */

/**
 * \file pco_nir_vk.c
 *
 * \brief PCO NIR Vulkan lowering pass.
 */

#include "nir.h"
#include "nir_builder.h"
#include "pco.h"
#include "pco_builder.h"
#include "pco_internal.h"
#include "util/macros.h"
#include "util/set.h"
#include "util/u_dynarray.h"

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

static bool has_binding(const pco_common_data *common, unsigned desc_set, unsigned binding)
{
   return desc_set < ARRAY_SIZE(common->desc_sets) &&
          common->desc_sets[desc_set].bindings &&
          binding < common->desc_sets[desc_set].binding_count;
}

/**
 * \brief Finds a descriptor that a shader uses but its descriptor data lacks.
 *
 * The lowering passes index the binding arrays without a bounds check, so
 * drivers must call this before pco_lower_nir().
 *
 * \param[in] nir NIR shader.
 * \param[in] data Shader data.
 * \param[out] desc_set Descriptor set of the missing binding.
 * \param[out] binding Missing binding.
 * \return True if a binding is missing.
 */
bool pco_nir_find_missing_binding(nir_shader *nir,
                                  const pco_data *data,
                                  unsigned *desc_set,
                                  unsigned *binding)
{
   nir_foreach_function_impl (impl, nir) {
      nir_foreach_block (block, impl) {
         nir_foreach_instr (instr, block) {
            if (instr->type == nir_instr_type_intrinsic) {
               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
               if (intr->intrinsic != nir_intrinsic_vulkan_resource_index)
                  continue;
               *desc_set = nir_intrinsic_desc_set(intr);
               *binding = nir_intrinsic_binding(intr);
            } else if (instr->type == nir_instr_type_deref) {
               nir_deref_instr *deref = nir_instr_as_deref(instr);
               if (deref->deref_type != nir_deref_type_var ||
                   !nir_deref_mode_is_one_of(deref, nir_var_uniform | nir_var_image))
                  continue;
               const struct glsl_type *type = glsl_without_array(deref->var->type);
               if (!glsl_type_is_image(type) && !glsl_type_is_texture(type) &&
                   !glsl_type_is_sampler(type))
                  continue;
               *desc_set = deref->var->data.descriptor_set;
               *binding = deref->var->data.binding;
            } else {
               continue;
            }

            if (!has_binding(&data->common, *desc_set, *binding))
               return true;
         }
      }
   }

   return false;
}

static void
set_resource_used(pco_common_data *common, unsigned desc_set, unsigned binding)
{
   assert(has_binding(common, desc_set, binding));
   pco_descriptor_set_data *desc_set_data = &common->desc_sets[desc_set];
   desc_set_data->used = true;

   pco_binding_data *binding_data = &desc_set_data->bindings[binding];
   binding_data->used = true;
}

static void
mark_resource_access(pco_common_data *common,
                     unsigned desc_set,
                     unsigned binding,
                     nir_def *elem)
{
   set_resource_used(common, desc_set, binding);
   pco_descriptor_set_data *desc_set_data = &common->desc_sets[desc_set];
   const pco_binding_data *binding_data = &desc_set_data->bindings[binding];
   if (binding_data->offset != ~0U && elem &&
       !nir_scalar_is_const(nir_scalar_resolved(elem, 0))) {
      desc_set_data->dynamic_access = true;
   }
}

/**
 * \brief Lowers load_vulkan_descriptor.
 *
 * Packs the descriptor set, binding, and array element.
 *
 * \param[in] b NIR builder.
 * \param[in] intr NIR intrinsic instruction.
 * \param[in] common Shader common data.
 * \return True if progress was made.
 */
static bool lower_load_vulkan_descriptor(nir_builder *b,
                                         nir_intrinsic_instr *intr,
                                         pco_common_data *common)
{
   b->cursor = nir_before_instr(&intr->instr);

   nir_def *elem = nir_imm_int(b, 0);
   bool has_elem = false;
   nir_intrinsic_instr *vk_res_idx = NULL;
   nir_def *cur = intr->src[0].ssa;
   while (true) {
      nir_intrinsic_instr *src_intr = nir_def_as_intrinsic(cur);
      if (src_intr->intrinsic == nir_intrinsic_vulkan_resource_reindex) {
         nir_def *idx = src_intr->src[1].ssa;
         elem = has_elem ? nir_iadd(b, elem, idx) : idx;
         has_elem = true;
         cur = src_intr->src[0].ssa;
      } else {
         assert(src_intr->intrinsic == nir_intrinsic_vulkan_resource_index);
         vk_res_idx = src_intr;
         nir_def *idx = vk_res_idx->src[0].ssa;
         elem = has_elem ? nir_iadd(b, elem, idx) : idx;
         break;
      }
   }

   assert(nir_intrinsic_desc_type(intr) == nir_intrinsic_desc_type(vk_res_idx));

   unsigned desc_set = nir_intrinsic_desc_set(vk_res_idx);
   unsigned binding = nir_intrinsic_binding(vk_res_idx);

   mark_resource_access(common, desc_set, binding, elem);

   uint32_t desc_set_binding = pco_pack_desc(desc_set, binding);
   nir_def *desc_ref =
      nir_vec3(b, nir_imm_int(b, desc_set_binding), elem, nir_imm_int(b, 0));
   nir_def_rewrite_uses(&intr->def, desc_ref);
   nir_instr_remove(&intr->instr);
   return true;
}

static nir_def *array_elem_from_deref(nir_builder *b, nir_deref_instr *deref)
{
   nir_def *array_elem = NULL;
   nir_deref_instr *cur = deref;
   while (cur && cur->deref_type != nir_deref_type_var) {
      if (cur->deref_type == nir_deref_type_array) {
         nir_def *idx = cur->arr.index.ssa;
         unsigned elem_mult = MAX2(glsl_get_aoa_size(cur->type), 1U);
         if (elem_mult > 1U)
            idx = nir_imul_imm(b, idx, elem_mult);
         array_elem = array_elem ? nir_iadd(b, array_elem, idx) : idx;
      } else {
         assert(cur->deref_type == nir_deref_type_cast);
      }

      cur = nir_deref_instr_parent(cur);
   }

   assert(cur && cur->deref_type == nir_deref_type_var);
   return array_elem ? array_elem : nir_imm_int(b, 0);
}

static inline bool is_comb_img_smp(unsigned desc_set,
                                   unsigned binding,
                                   const pco_common_data *common)
{
   const pco_descriptor_set_data *desc_set_data = &common->desc_sets[desc_set];
   assert(desc_set_data->bindings && binding < desc_set_data->binding_count);

   const pco_binding_data *binding_data = &desc_set_data->bindings[binding];
   return binding_data->is_img_smp;
}

static bool lower_tex_deref_to_binding(nir_builder *b,
                                       nir_tex_instr *tex,
                                       unsigned deref_index,
                                       pco_common_data *common)
{
   nir_tex_src *deref_src = &tex->src[deref_index];
   nir_deref_instr *deref = nir_def_as_deref(deref_src->src.ssa);

   b->cursor = nir_before_instr(&tex->instr);

   nir_variable *var = nir_deref_instr_get_variable(deref);
   assert(var);
   unsigned desc_set = var->data.descriptor_set;
   unsigned binding = var->data.binding;
   nir_def *elem = array_elem_from_deref(b, deref);

   mark_resource_access(common, desc_set, binding, elem);

   uint32_t desc_set_binding = pco_pack_desc(desc_set, binding);
   if (deref_src->src_type == nir_tex_src_texture_deref) {
      tex->texture_index = desc_set_binding;
      deref_src->src_type = nir_tex_src_backend1;
      /* Pass along the access flags via the backend flags while preserving
       * sampler-kind tags set for mutable descriptor disambiguation.
       */
      tex->backend_flags =
         (tex->backend_flags & PCO_TEX_BACKEND_FLAG_MASK) | var->data.access;
   } else {
      tex->sampler_index = desc_set_binding;
      deref_src->src_type = nir_tex_src_backend2;
      if (glsl_type_is_bare_sampler(glsl_without_array(var->type)))
         tex->backend_flags |= PCO_TEX_BACKEND_FLAG_BARE_SAMPLER;
      else
         tex->backend_flags |= PCO_TEX_BACKEND_FLAG_COMBINED;
   }

   nir_src_rewrite(&deref_src->src, elem);
   return true;
}

static bool
add_txf_sampler(nir_builder *b, nir_tex_instr *tex, pco_common_data *common)
{
   int deref_index = nir_tex_instr_src_index(tex, nir_tex_src_backend1);
   assert(deref_index >= 0);
   nir_tex_src *deref_src = &tex->src[deref_index];

   unsigned desc_set;
   unsigned binding;
   pco_unpack_desc(tex->texture_index, &desc_set, &binding);
   nir_def *elem = deref_src->src.ssa;

   /* If it's not a combined image/sampler, use the point sampler. */
   if (!is_comb_img_smp(desc_set, binding, common)) {
      desc_set = PCO_POINT_SAMPLER;
      binding = PCO_POINT_SAMPLER;
      elem = nir_imm_int(b, 0);

      common->uses.point_sampler = true;
   }

   tex->sampler_index = pco_pack_desc(desc_set, binding);
   nir_tex_instr_add_src(tex, nir_tex_src_backend2, elem);
   return true;
}

static inline bool
lower_tex_derefs(nir_builder *b, nir_tex_instr *tex, pco_common_data *common)
{
   int deref_index;
   bool progress = false;

   deref_index = nir_tex_instr_src_index(tex, nir_tex_src_texture_deref);
   if (deref_index >= 0)
      progress |= lower_tex_deref_to_binding(b, tex, deref_index, common);

   deref_index = nir_tex_instr_src_index(tex, nir_tex_src_sampler_deref);
   if (deref_index >= 0)
      progress |= lower_tex_deref_to_binding(b, tex, deref_index, common);
   else if (tex->op == nir_texop_txf || tex->op == nir_texop_txf_ms)
      progress |= add_txf_sampler(b, tex, common);

   return progress;
}

static bool
lower_image_derefs(nir_builder *b, nir_intrinsic_instr *intr, pco_data *data)
{
   nir_src *deref_src = &intr->src[0];
   nir_deref_instr *deref = nir_src_as_deref(*deref_src);
   b->cursor = nir_before_instr(&intr->instr);

   nir_variable *var = nir_deref_instr_get_variable(deref);
   assert(var);

   unsigned desc_set = var->data.descriptor_set;
   unsigned binding = var->data.binding;
   nir_def *elem = array_elem_from_deref(b, deref);
   mark_resource_access(&data->common, desc_set, binding, elem);

   if (nir_intrinsic_format(intr) == PIPE_FORMAT_NONE)
      nir_intrinsic_set_format(intr, var->data.image.format);

   enum glsl_sampler_dim image_dim = nir_intrinsic_image_dim(intr);
   bool ia = image_dim == GLSL_SAMPLER_DIM_SUBPASS ||
             image_dim == GLSL_SAMPLER_DIM_SUBPASS_MS;

   if (ia) {
      unsigned ia_idx = var->data.index;
      nir_scalar elem_scalar = nir_scalar_resolved(elem, 0);
      bool onchip = false;
      if (ia_idx != (unsigned)NIR_VARIABLE_NO_INDEX &&
          nir_scalar_is_const(elem_scalar)) {
         uint64_t elem_idx = nir_scalar_as_uint(elem_scalar);
         if (elem_idx < ARRAY_SIZE(data->fs.ia_formats) &&
             ia_idx < ARRAY_SIZE(data->fs.ia_formats) - elem_idx) {
            ia_idx += (unsigned)elem_idx;
            onchip = !data->fs.ia_by_location &&
                     data->fs.ia_formats[ia_idx] != PIPE_FORMAT_NONE;

            bool is_stencil = data->fs.ia_has_stencil & BITFIELD_BIT(ia_idx);
            is_stencil &= glsl_get_sampler_result_type(
                             glsl_without_array_or_matrix(var->type)) !=
                          GLSL_TYPE_FLOAT;
            onchip &= !is_stencil;
         }
      }

      if (onchip) {
         nir_def *index = nir_vec4(b,
                                   nir_imm_int(b, desc_set),
                                   nir_imm_int(b, binding),
                                   elem,
                                   nir_imm_int(b, ia_idx));

         nir_intrinsic_set_access(intr, nir_intrinsic_access(intr) | var->data.access);

         nir_src_rewrite(deref_src, index);

         return true;
      }

      /* Sampler not needed for on-chip input attachments. */
      data->common.uses.ia_sampler = true;
   } else if (intr->intrinsic == nir_intrinsic_image_deref_load ||
              intr->intrinsic == nir_intrinsic_image_deref_store) {
      /* Sampler not needed for other types of image accesses. */
      data->common.uses.point_sampler = true;
   }

   nir_def *index =
      nir_vec3(b, nir_imm_int(b, desc_set), nir_imm_int(b, binding), elem);

   nir_intrinsic_set_access(intr, nir_intrinsic_access(intr) | var->data.access);

   nir_src_rewrite(deref_src, index);

   return true;
}

static bool lower_is_null_descriptor(nir_builder *b, nir_intrinsic_instr *intr)
{
   nir_src *deref_src = &intr->src[0];
   nir_deref_instr *deref = nir_src_as_deref(*deref_src);

   /* Will be taken care of by lower_load_vulkan_descriptor. */
   if (!deref)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_variable *var = nir_deref_instr_get_variable(deref);
   assert(var);
   unsigned desc_set = var->data.descriptor_set;
   unsigned binding = var->data.binding;
   nir_def *elem = array_elem_from_deref(b, deref);

   uint32_t desc_set_binding = pco_pack_desc(desc_set, binding);
   nir_def *index = nir_vec2(b, nir_imm_int(b, desc_set_binding), elem);

   nir_src_rewrite(deref_src, index);
   return true;
}

/**
 * \brief Lowers a Vulkan-related texture instruction.
 *
 * \param[in] b NIR builder.
 * \param[in] tex NIR texture instruction.
 * \param[in] cb_data User callback data.
 * \return True if progress was made.
 */
static bool lower_vk_tex(nir_builder *b, nir_tex_instr *tex, void *cb_data)
{
   pco_data *data = cb_data;
   pco_common_data *common = &data->common;
   if (nir_tex_instr_src_index(tex, nir_tex_src_texture_deref) >= 0 ||
       nir_tex_instr_src_index(tex, nir_tex_src_sampler_deref) >= 0) {
      return lower_tex_derefs(b, tex, common);
   }
   return false;
}

/**
 * \brief Lowers a Vulkan-related intrinsic instruction.
 *
 * \param[in] b NIR builder.
 * \param[in] intr NIR intrinsic instruction.
 * \param[in] cb_data User callback data.
 * \return True if progress was made.
 */
static bool
lower_vk_intr(nir_builder *b, nir_intrinsic_instr *intr, void *cb_data)
{
   pco_data *data = cb_data;
   pco_common_data *common = &data->common;

   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_vulkan_descriptor:
      return lower_load_vulkan_descriptor(b, intr, common);

   case nir_intrinsic_image_deref_load:
   case nir_intrinsic_image_deref_input_attachment_load:
   case nir_intrinsic_image_deref_depth_input_attachment_load:
   case nir_intrinsic_image_deref_stencil_input_attachment_load:
   case nir_intrinsic_image_deref_store:
   case nir_intrinsic_image_deref_atomic:
   case nir_intrinsic_image_deref_atomic_swap:
   case nir_intrinsic_image_deref_size:
   case nir_intrinsic_image_deref_samples:
      return lower_image_derefs(b, intr, data);

   case nir_intrinsic_is_null_descriptor:
      return lower_is_null_descriptor(b, intr);

   default:
      break;
   }
   return false;
}

/**
 * \brief Vulkan lowering pass.
 *
 * \param[in,out] shader NIR shader.
 * \param[in,out] data Shader data.
 * \return True if the pass made progress.
 */
bool pco_nir_lower_vk(nir_shader *shader, pco_data *data)
{
   bool progress = false;

   progress |= nir_shader_intrinsics_pass(shader,
                                          lower_vk_intr,
                                          nir_metadata_control_flow,
                                          data);
   progress |= nir_shader_tex_pass(shader,
                                   lower_vk_tex,
                                   nir_metadata_control_flow,
                                   data);

   return progress;
}

struct pointer_bindings {
   struct util_dynarray list;
   struct set *visited;
   bool unknown;
};

struct pointer_binding {
   nir_intrinsic_instr *index;
   /* Array element if it's the same constant for the whole pointer. */
   bool const_elem;
   uint32_t elem;
};

static void add_pointer_binding(struct pointer_bindings *bindings, nir_intrinsic_instr *index,
                                bool const_elem, uint32_t elem)
{
   util_dynarray_foreach (&bindings->list, struct pointer_binding, it) {
      if (nir_intrinsic_desc_set(it->index) == nir_intrinsic_desc_set(index) &&
          nir_intrinsic_binding(it->index) == nir_intrinsic_binding(index)) {
         it->const_elem &= const_elem && it->elem == elem;
         return;
      }
   }
   struct pointer_binding binding = { index, const_elem, elem };
   util_dynarray_append(&bindings->list, binding);
}

static void gather_pointer_bindings(struct pointer_bindings *bindings, nir_scalar s)
{
   s = nir_scalar_resolved(s.def, s.comp);
   /* Null and undefined pointers can't be accessed. */
   if (nir_scalar_is_const(s) || nir_scalar_is_undef(s))
      return;

   nir_instr *instr = nir_def_instr(s.def);
   if (instr->type == nir_instr_type_phi ||
       (nir_scalar_is_alu(s) && nir_scalar_alu_op(s) == nir_op_bcsel)) {
      bool found;
      _mesa_set_search_or_add(bindings->visited, instr, &found);
      if (found)
         return;
   }

   if (nir_scalar_is_alu(s) && nir_scalar_alu_op(s) == nir_op_bcsel) {
      gather_pointer_bindings(bindings, nir_scalar_chase_alu_src(s, 1));
      gather_pointer_bindings(bindings, nir_scalar_chase_alu_src(s, 2));
      return;
   }

   if (instr->type == nir_instr_type_phi) {
      nir_foreach_phi_src (src, nir_instr_as_phi(instr))
         gather_pointer_bindings(bindings, nir_get_scalar(src->src.ssa, s.comp));
      return;
   }

   if (nir_scalar_is_intrinsic(s) &&
       nir_scalar_intrinsic_op(s) == nir_intrinsic_load_vulkan_descriptor) {
      nir_def *def = nir_scalar_as_intrinsic(s)->src[0].ssa;
      bool reindexed = false;
      while (nir_def_is_intrinsic(def)) {
         nir_intrinsic_instr *index = nir_def_as_intrinsic(def);
         if (index->intrinsic == nir_intrinsic_vulkan_resource_reindex) {
            reindexed = true;
            def = index->src[0].ssa;
            continue;
         }
         if (index->intrinsic != nir_intrinsic_vulkan_resource_index)
            break;
         const bool const_elem = !reindexed && nir_src_is_const(index->src[0]);
         add_pointer_binding(bindings, index, const_elem,
                             const_elem ? nir_src_as_uint(index->src[0]) : 0);
         return;
      }
   }

   bindings->unknown = true;
}

static bool lower_variable_pointer(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *cb_data)
{
   switch (intr->intrinsic) {
   case nir_intrinsic_load_ssbo:
   case nir_intrinsic_store_ssbo:
   case nir_intrinsic_ssbo_atomic:
   case nir_intrinsic_ssbo_atomic_swap:
   case nir_intrinsic_get_ssbo_size:
      break;
   default:
      return false;
   }

   const unsigned src = intr->intrinsic == nir_intrinsic_store_ssbo ? 1 : 0;
   nir_def *ptr = intr->src[src].ssa;
   nir_scalar s = nir_scalar_resolved(ptr, 0);
   if (nir_scalar_is_const(s) ||
       (nir_scalar_is_intrinsic(s) &&
        nir_scalar_intrinsic_op(s) == nir_intrinsic_load_vulkan_descriptor))
      return false;

   struct pointer_bindings bindings = {
      .list = UTIL_DYNARRAY_INIT,
      .visited = _mesa_pointer_set_create(NULL),
   };
   gather_pointer_bindings(&bindings, s);
   _mesa_set_destroy(bindings.visited, NULL);

   /* The pointer went through memory, so it can be any that the shader takes. */
   if (bindings.unknown) {
      nir_foreach_block (block, b->impl) {
         nir_foreach_instr (instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *index = nir_instr_as_intrinsic(instr);
            if (index->intrinsic != nir_intrinsic_vulkan_resource_index)
               continue;
            if (nir_intrinsic_desc_type(index) == nir_descriptor_type_storage_buffer)
               add_pointer_binding(&bindings, index, false, 0);
         }
      }
   }

   const struct pointer_binding *list = bindings.list.data;
   const unsigned count =
      util_dynarray_num_elements(&bindings.list, struct pointer_binding);
   const bool has_def = nir_intrinsic_infos[intr->intrinsic].has_dest;

   b->cursor = nir_before_instr(&intr->instr);
   if (!count) {
      if (has_def)
         nir_def_rewrite_uses(&intr->def, nir_imm_zero(b, intr->def.num_components,
                                                      intr->def.bit_size));
      nir_instr_remove(&intr->instr);
      util_dynarray_fini(&bindings.list);
      return true;
   }

   nir_def **results = has_def ? malloc(count * sizeof(*results)) : NULL;
   nir_def *desc = nir_channel(b, ptr, 0);
   for (unsigned i = 0; i < count; i++) {
      nir_intrinsic_instr *leaf = list[i].index;
      if (i + 1 < count) {
         nir_push_if(b, nir_ieq_imm(b, desc, pco_pack_desc(nir_intrinsic_desc_set(leaf),
                                                           nir_intrinsic_binding(leaf))));
      }

      nir_def *elem = list[i].const_elem ? nir_imm_int(b, list[i].elem) : nir_channel(b, ptr, 1);
      nir_intrinsic_instr *index =
         nir_instr_as_intrinsic(nir_instr_clone(b->shader, &leaf->instr));
      nir_builder_instr_insert(b, &index->instr);
      nir_src_rewrite(&index->src[0], elem);
      nir_def *base = nir_load_vulkan_descriptor(b, index->def.num_components, 32, &index->def,
                                                 .desc_type = nir_intrinsic_desc_type(leaf));

      base = nir_trim_vector(b, base, ptr->num_components);

      nir_intrinsic_instr *access =
         nir_instr_as_intrinsic(nir_instr_clone(b->shader, &intr->instr));
      nir_builder_instr_insert(b, &access->instr);
      nir_src_rewrite(&access->src[src], base);
      if (has_def)
         results[i] = &access->def;
      if (i + 1 < count)
         nir_push_else(b, NULL);
   }
   for (unsigned i = count - 1; i-- > 0;) {
      nir_pop_if(b, NULL);
      if (has_def)
         results[i] = nir_if_phi(b, results[i], results[i + 1]);
   }
   if (has_def)
      nir_def_rewrite_uses(&intr->def, results[0]);
   nir_instr_remove(&intr->instr);
   free(results);
   util_dynarray_fini(&bindings.list);
   return true;
}

/**
 * \brief Lowers accesses through pointers that can point to several buffers.
 *
 * Descriptor bindings must be constant, so this branches on the binding. Runs
 * between nir_lower_explicit_io() and pco_nir_lower_vk(); the comparison relies
 * on the packed value that the latter gives descriptors.
 *
 * \param[in,out] shader NIR shader.
 * \return True if the pass made progress.
 */
bool pco_nir_lower_variable_pointers(nir_shader *shader)
{
   return nir_shader_intrinsics_pass(shader, lower_variable_pointer, nir_metadata_none, NULL);
}
