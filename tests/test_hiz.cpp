//============================================================================
// Regression tests for EmberGL Hi-Z initialization, update, and culling.
//
// Build & run from repo root:
//   g++ -O2 -std=c++17 -Wall -Wextra -Isrc tests/test_hiz.cpp
//       src/egl_core.cpp src/egl_rasterizer.cpp
//       src/egl_rasterizer_cache.cpp src/egl_rasterizer_tiling.cpp
//       -o test_hiz && ./test_hiz
//============================================================================

#include "egl_device.h"
#include "egl_shaders.h"
#include <cstdio>
#include <cstring>

EGL_USING_NAMESPACE

namespace
{
  struct quad_psc_base: rasterizer_psc_base
  {
    enum {rt0_fmt=pixfmt_r8g8b8a8};
    enum {tbfc_mode=rstate_tbfc_none};
    enum {bci_mode=rstate_bcimode_noperspective};
    enum {vertex_cache=false};
  };

  inline void zero_raw(void *p, size_t n)
  {
    std::memset(p, 0, n);
  }

  template<e_depth_format DepthFmt, e_rstate_depth_func DepthFunc, bool EnableHizTest>
  struct solid_quad_psc: quad_psc_base
  {
    enum {depth_format=DepthFmt};
    enum {depth_func=DepthFunc};
    enum {depth_write=true};
    enum {hiz_test=EnableHizTest};
    enum {hiz_update=true};

    // Normalized screen-space rectangle [x0, x1] x [y0, y1] in [0, 1] and constant depth z in [0, 1].
    float x0, y0, x1, y1, z;
    uint8_t r, g, b;
    mutable int *tform_counter;
    mutable int *shade_counter;

    solid_quad_psc()
      :x0(0), y0(0), x1(1), y1(1), z(0.5f), r(0), g(0), b(0), tform_counter(0), shade_counter(0)
    {}

    solid_quad_psc(float x0_, float y0_, float x1_, float y1_, float z_, uint8_t r_, uint8_t g_, uint8_t b_, int *tform_cnt_=0, int *shade_cnt_=0)
      :x0(x0_), y0(y0_), x1(x1_), y1(y1_), z(z_), r(r_), g(g_), b(b_), tform_counter(tform_cnt_), shade_counter(shade_cnt_)
    {}

    EGL_INLINE rasterizer_local_cluster_index_t num_clusters() const {return 1;}
    EGL_INLINE const void *cluster(rasterizer_local_cluster_index_t) const {return 0;}
    EGL_INLINE uint8_t num_cluster_vertices(const void*) const {return 4;}
    EGL_INLINE uint8_t num_cluster_triangles(const void*) const {return 2;}

    EGL_INLINE void bin_cluster(rasterizer_tiling &tiling_, const pso_state&, rasterizer_dispatch_index_t dispatch_idx_, rasterizer_local_cluster_index_t) const
    {
      tiling_.add_cluster(vec3f(x0, y0, z), vec3f(x1, y1, z), dispatch_idx_, 0);
    }

    EGL_INLINE void tform_cluster(ptv_fmt *ptvs_, const pso_state&, const void*) const
    {
      if(tform_counter)
        ++(*tform_counter);
      // Map normalized [0, 1] x [0, 1] (top-left origin) to NDC [-1, 1] x [1, -1].
      float nx0=2.0f*x0-1.0f;
      float nx1=2.0f*x1-1.0f;
      float ny0=1.0f-2.0f*y0;
      float ny1=1.0f-2.0f*y1;
      ptvs_[0].pos=vec4f(nx0, ny0, z, 1.0f);
      ptvs_[1].pos=vec4f(nx1, ny0, z, 1.0f);
      ptvs_[2].pos=vec4f(nx1, ny1, z, 1.0f);
      ptvs_[3].pos=vec4f(nx0, ny1, z, 1.0f);
    }

    EGL_INLINE void setup_primitive(const void*, uint8_t prim_idx_, uint8_t vidx_[3]) const
    {
      if(prim_idx_==0)
      {
        vidx_[0]=0; vidx_[1]=1; vidx_[2]=2;
      }
      else
      {
        vidx_[0]=0; vidx_[1]=2; vidx_[2]=3;
      }
    }

    template<class PSC>
    EGL_INLINE void shade_pixel(rasterizer_pixel_out<PSC> &psout_, const pso_state&, const ptv_fmt&, const ptv_fmt&, const ptv_fmt&, const vec3f&, uint8_t) const
    {
      if(shade_counter)
        ++(*shade_counter);
      pixel<pixfmt_r8g8b8a8> px;
      px.v=(uint32_t(0xff)<<24)|(uint32_t(b)<<16)|(uint32_t(g)<<8)|uint32_t(r);
      psout_.export_rt0(px);
    }
  };

  template<e_depth_format DepthFmt>
  struct test_mem_cfg: rasterizer_memory_cfg_base
  {
    enum {depth_format=DepthFmt};
    enum {depth_hiz=true};
    enum {rt0_fmt=pixfmt_r8g8b8a8};
    enum {tile_width=64, tile_height=64};
    enum {tile_order=tileorder_morton};
  };

  int g_failures=0;

  #define CHECK(cond, ...) do { \
    if(!(cond)) { \
      std::printf("FAIL [%s:%d]: ", __FILE__, __LINE__); \
      std::printf(__VA_ARGS__); \
      std::printf("\n"); \
      ++g_failures; \
    } \
  } while(0)

  // Bug 1: rasterizer::clear_depth() must clear the entire uint16_t Hi-Z buffer,
  // not just half of it (missing sizeof(uint16_t)).
  template<e_depth_format DepthFmt>
  void test_clear_depth_hiz_size(const char *fmt_name)
  {
    typedef graphics_device_mem<pixfmt_r8g8b8a8, 64, 64> dev_t;
    static pixel<pixfmt_r8g8b8a8> fb_hiz[64*64];
    static pixel<pixfmt_r8g8b8a8> fb_ref[64*64];
    zero_raw(fb_hiz, sizeof(fb_hiz));
    zero_raw(fb_ref, sizeof(fb_ref));

    dev_t dev;
    rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem;
    // Zero-initialize rasterizer_memory just like static globals in EmberGL examples.
    zero_raw(&mem, sizeof(mem));
    dev.init(fb_hiz);
    mem.init(dev);
    dev.clear_depth(cleardepth_max);

    const uint16_t *hiz=dev.depth_target().hiz_data;
    const size_t num_hiz_entries=(64*64)/rasterizer_hiz_tile_pixels; // 16 entries
    for(size_t i=0; i<num_hiz_entries; ++i)
      CHECK(hiz[i]==0xffff, "%s clear_depth(cleardepth_max): hiz[%zu]=0x%04x, expected 0xffff", fmt_name, i, (unsigned)hiz[i]);

    // Also test clearing dirty 0xffff entries to 0x0000 with cleardepth_min.
    std::memset(mem.depth_hiz_tile, 0xff, sizeof(mem.depth_hiz_tile));
    dev.clear_depth(cleardepth_min);
    for(size_t i=0; i<num_hiz_entries; ++i)
      CHECK(hiz[i]==0x0000, "%s clear_depth(cleardepth_min): hiz[%zu]=0x%04x, expected 0x0000", fmt_name, i, (unsigned)hiz[i]);

    // End-to-end visual check: after clear_depth(cleardepth_max) on zeroed memory,
    // dispatch 0 draws in the top-left [0, 16)x[0, 16), dispatch 1 draws a visible
    // quad in the bottom half [0, 64)x[32, 64). Without the sizeof(uint16_t) fix,
    // the bottom-half Hi-Z entries remain 0x0000 and dispatch 1 is falsely culled!
    zero_raw(&mem, sizeof(mem));
    dev.init(fb_hiz);
    mem.init(dev);
    dev.clear_depth(cleardepth_max);

    int d1_tform_hiz=0;
    dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, true>(0.0f, 0.0f, 0.25f, 0.25f, 0.5f, 200, 10, 10));
    dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, true>(0.0f, 0.5f, 1.0f, 1.0f, 0.5f, 10, 220, 30, &d1_tform_hiz));
    dev.commit();

    // Reference with hiz_test=false
    dev_t dev_ref;
    rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem_ref;
    zero_raw(&mem_ref, sizeof(mem_ref));
    dev_ref.init(fb_ref);
    mem_ref.init(dev_ref);
    dev_ref.clear_depth(cleardepth_max);
    dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, false>(0.0f, 0.0f, 0.25f, 0.25f, 0.5f, 200, 10, 10));
    dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, false>(0.0f, 0.5f, 1.0f, 1.0f, 0.5f, 10, 220, 30));
    dev_ref.commit();

    CHECK(d1_tform_hiz==1, "%s bottom-half visible cluster was falsely culled (tform_count=%d)", fmt_name, d1_tform_hiz);
    CHECK(std::memcmp(fb_hiz, fb_ref, sizeof(fb_hiz))==0, "%s framebuffer mismatch vs hiz_test=false after clear_depth(cleardepth_max)", fmt_name);
  }

  // Bugs 2 & 3: min-Hi-Z (rstate_depthfunc_greater / greater_equal) must update Hi-Z tiles
  // with the true tile minimum depth (not 0) and cull occluded clusters using min_hiz=0xffff.
  template<e_depth_format DepthFmt>
  void test_min_hiz_culling(const char *fmt_name)
  {
    typedef graphics_device_mem<pixfmt_r8g8b8a8, 64, 64> dev_t;
    static pixel<pixfmt_r8g8b8a8> fb_hiz[64*64];
    static pixel<pixfmt_r8g8b8a8> fb_ref[64*64];

    // Case A: Full occluder at z=0.75, fully occluded cluster behind it at z=0.25,
    // plus a closer (larger z in reverse-Z) visible cluster in the center at z=0.90.
    {
      zero_raw(fb_hiz, sizeof(fb_hiz));
      zero_raw(fb_ref, sizeof(fb_ref));

      dev_t dev;
      rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem;
      zero_raw(&mem, sizeof(mem));
      dev.init(fb_hiz);
      mem.init(dev);
      dev.clear_depth(cleardepth_min);

      int occ_tform=0, hidden_tform=0, hidden_shade=0, front_tform=0;
      // Dispatch 0: full-tile occluder at z=0.75
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, true>(0.0f, 0.0f, 1.0f, 1.0f, 0.75f, 40, 80, 120, &occ_tform));
      // Dispatch 1: fully occluded quad at z=0.25 (< 0.75) -> MUST be culled by min-Hi-Z!
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, true>(0.0f, 0.0f, 1.0f, 1.0f, 0.25f, 255, 0, 0, &hidden_tform, &hidden_shade));
      // Dispatch 2: visible quad in front at z=0.90 (> 0.75) -> MUST NOT be culled!
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, true>(0.25f, 0.25f, 0.75f, 0.75f, 0.90f, 20, 240, 60, &front_tform));
      dev.commit();

      // Reference with hiz_test=false
      dev_t dev_ref;
      rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem_ref;
      zero_raw(&mem_ref, sizeof(mem_ref));
      dev_ref.init(fb_ref);
      mem_ref.init(dev_ref);
      dev_ref.clear_depth(cleardepth_min);
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, false>(0.0f, 0.0f, 1.0f, 1.0f, 0.75f, 40, 80, 120));
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, false>(0.0f, 0.0f, 1.0f, 1.0f, 0.25f, 255, 0, 0));
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, false>(0.25f, 0.25f, 0.75f, 0.75f, 0.90f, 20, 240, 60));
      dev_ref.commit();

      CHECK(occ_tform==1, "%s min-Hi-Z occluder tform_count=%d, expected 1", fmt_name, occ_tform);
      CHECK(hidden_tform==0, "%s min-Hi-Z occluded cluster was NOT culled (tform_count=%d, expected 0)", fmt_name, hidden_tform);
      CHECK(hidden_shade==0, "%s min-Hi-Z occluded cluster shaded %d pixels, expected 0", fmt_name, hidden_shade);
      CHECK(front_tform==1, "%s min-Hi-Z visible front cluster was falsely culled (tform_count=%d)", fmt_name, front_tform);
      CHECK(std::memcmp(fb_hiz, fb_ref, sizeof(fb_hiz))==0, "%s min-Hi-Z Case A framebuffer mismatch vs hiz_test=false", fmt_name);
    }

    // Case B: Partial occluder covers only top half [0, 64)x[0, 32) at z=0.75; bottom half stays 0.0.
    // A cluster spanning the whole tile at z=0.25 must NOT be culled (min_hiz across tile is 0),
    // while a cluster strictly inside the top half at z=0.25 MUST be culled!
    {
      zero_raw(fb_hiz, sizeof(fb_hiz));
      zero_raw(fb_ref, sizeof(fb_ref));

      dev_t dev;
      rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem;
      zero_raw(&mem, sizeof(mem));
      dev.init(fb_hiz);
      mem.init(dev);
      dev.clear_depth(cleardepth_min);

      int top_hidden_tform=0, span_tform=0;
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater, true>(0.0f, 0.0f, 1.0f, 0.5f, 0.75f, 50, 100, 150));
      // Strictly inside occluded top half -> MUST be culled
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater, true>(0.0f, 0.0f, 0.9f, 0.45f, 0.25f, 255, 0, 0, &top_hidden_tform));
      // Spans both occluded top half and unoccluded bottom half -> MUST NOT be culled
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater, true>(0.0f, 0.0f, 1.0f, 1.0f, 0.25f, 180, 180, 40, &span_tform));
      dev.commit();

      dev_t dev_ref;
      rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem_ref;
      zero_raw(&mem_ref, sizeof(mem_ref));
      dev_ref.init(fb_ref);
      mem_ref.init(dev_ref);
      dev_ref.clear_depth(cleardepth_min);
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater, false>(0.0f, 0.0f, 1.0f, 0.5f, 0.75f, 50, 100, 150));
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater, false>(0.0f, 0.0f, 0.9f, 0.45f, 0.25f, 255, 0, 0));
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater, false>(0.0f, 0.0f, 1.0f, 1.0f, 0.25f, 180, 180, 40));
      dev_ref.commit();

      CHECK(top_hidden_tform==0, "%s partial min-Hi-Z top occluded cluster was NOT culled (tform_count=%d)", fmt_name, top_hidden_tform);
      CHECK(span_tform==1, "%s partial min-Hi-Z spanning cluster was falsely culled (tform_count=%d)", fmt_name, span_tform);
      CHECK(std::memcmp(fb_hiz, fb_ref, sizeof(fb_hiz))==0, "%s min-Hi-Z Case B framebuffer mismatch vs hiz_test=false", fmt_name);
    }

    // Case C: Non-uniform depth inside one 16x16 Hi-Z tile: first pixel at z=0.80, another quad
    // inside the same tile at z=0.60, so tile minimum is 0.60 (not 0.80 and not 0.0).
    // A cluster at z=0.70 must NOT be culled (since 0.60 < 0.70), while a cluster at z=0.40 MUST be culled!
    {
      zero_raw(fb_hiz, sizeof(fb_hiz));
      zero_raw(fb_ref, sizeof(fb_ref));

      dev_t dev;
      rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem;
      zero_raw(&mem, sizeof(mem));
      dev.init(fb_hiz);
      mem.init(dev);
      dev.clear_depth(cleardepth_min);

      int mid_tform=0, low_tform=0;
      // Cover entire tile with z=0.60 first, then overwrite top-left 8x8 pixels with z=0.80
      // (so zbuf[0] == 0.80, while the rest of Hi-Z tile (0,0) has 0.60 -> true tile_minz == 0.60!)
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, true>(0.0f, 0.0f, 1.0f, 1.0f, 0.60f, 30, 60, 90));
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, true>(0.0f, 0.0f, 0.125f, 0.125f, 0.80f, 90, 120, 150));
      // Cluster at z=0.70 over Hi-Z tile (0,0): must NOT be culled because tile min is 0.60 < 0.70!
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, true>(0.0f, 0.0f, 0.24f, 0.24f, 0.70f, 200, 200, 10, &mid_tform));
      // Cluster at z=0.40 over Hi-Z tile (0,0): MUST be culled because tile min is 0.60 > 0.40!
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, true>(0.0f, 0.0f, 0.24f, 0.24f, 0.40f, 255, 0, 255, &low_tform));
      dev.commit();

      dev_t dev_ref;
      rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem_ref;
      zero_raw(&mem_ref, sizeof(mem_ref));
      dev_ref.init(fb_ref);
      mem_ref.init(dev_ref);
      dev_ref.clear_depth(cleardepth_min);
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, false>(0.0f, 0.0f, 1.0f, 1.0f, 0.60f, 30, 60, 90));
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, false>(0.0f, 0.0f, 0.125f, 0.125f, 0.80f, 90, 120, 150));
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, false>(0.0f, 0.0f, 0.24f, 0.24f, 0.70f, 200, 200, 10));
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, false>(0.0f, 0.0f, 0.24f, 0.24f, 0.40f, 255, 0, 255));
      dev_ref.commit();

      CHECK(mid_tform==1, "%s min-Hi-Z non-uniform tile mid cluster (z=0.70) was falsely culled (tform_count=%d)", fmt_name, mid_tform);
      CHECK(low_tform==0, "%s min-Hi-Z non-uniform tile occluded cluster (z=0.40) was NOT culled (tform_count=%d)", fmt_name, low_tform);
      CHECK(std::memcmp(fb_hiz, fb_ref, sizeof(fb_hiz))==0, "%s min-Hi-Z Case C framebuffer mismatch vs hiz_test=false", fmt_name);
    }

    // Case D: Standard max-Hi-Z sanity check (rstate_depthfunc_less_equal)
    {
      zero_raw(fb_hiz, sizeof(fb_hiz));
      zero_raw(fb_ref, sizeof(fb_ref));

      dev_t dev;
      rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem;
      zero_raw(&mem, sizeof(mem));
      dev.init(fb_hiz);
      mem.init(dev);
      dev.clear_depth(cleardepth_max);

      int hidden_tform=0, front_tform=0;
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, true>(0.0f, 0.0f, 1.0f, 1.0f, 0.25f, 40, 80, 120));
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, true>(0.0f, 0.0f, 1.0f, 1.0f, 0.75f, 255, 0, 0, &hidden_tform));
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, true>(0.25f, 0.25f, 0.75f, 0.75f, 0.10f, 20, 240, 60, &front_tform));
      dev.commit();

      dev_t dev_ref;
      rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem_ref;
      zero_raw(&mem_ref, sizeof(mem_ref));
      dev_ref.init(fb_ref);
      mem_ref.init(dev_ref);
      dev_ref.clear_depth(cleardepth_max);
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, false>(0.0f, 0.0f, 1.0f, 1.0f, 0.25f, 40, 80, 120));
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, false>(0.0f, 0.0f, 1.0f, 1.0f, 0.75f, 255, 0, 0));
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, false>(0.25f, 0.25f, 0.75f, 0.75f, 0.10f, 20, 240, 60));
      dev_ref.commit();

      CHECK(hidden_tform==0, "%s max-Hi-Z occluded cluster was NOT culled (tform_count=%d)", fmt_name, hidden_tform);
      CHECK(front_tform==1, "%s max-Hi-Z visible front cluster was falsely culled (tform_count=%d)", fmt_name, front_tform);
      CHECK(std::memcmp(fb_hiz, fb_ref, sizeof(fb_hiz))==0, "%s max-Hi-Z framebuffer mismatch vs hiz_test=false", fmt_name);
    }

    // Case E: Mode switch mid-tile (cleardepth_max -> first dispatch less_equal -> second dispatch greater_equal)
    {
      zero_raw(fb_hiz, sizeof(fb_hiz));
      zero_raw(fb_ref, sizeof(fb_ref));

      dev_t dev;
      rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem;
      zero_raw(&mem, sizeof(mem));
      dev.init(fb_hiz);
      mem.init(dev);
      dev.clear_depth(cleardepth_max);

      int hidden_after_switch=0;
      // Dispatch 0 (less_equal): writes full-tile z=0.80
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, true>(0.0f, 0.0f, 1.0f, 1.0f, 0.80f, 60, 60, 200));
      // Dispatch 1 (greater_equal): triggers mode switch max->min + full-tile update_hiz(hizmode_min),
      // and tests z=0.30 against tile min 0.80 -> MUST be culled!
      dev.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, true>(0.0f, 0.0f, 1.0f, 1.0f, 0.30f, 255, 0, 0, &hidden_after_switch));
      dev.commit();

      dev_t dev_ref;
      rasterizer_memory<dev_t, test_mem_cfg<DepthFmt> > mem_ref;
      zero_raw(&mem_ref, sizeof(mem_ref));
      dev_ref.init(fb_ref);
      mem_ref.init(dev_ref);
      dev_ref.clear_depth(cleardepth_max);
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_less_equal, false>(0.0f, 0.0f, 1.0f, 1.0f, 0.80f, 60, 60, 200));
      dev_ref.dispatch_pso(solid_quad_psc<DepthFmt, rstate_depthfunc_greater_equal, false>(0.0f, 0.0f, 1.0f, 1.0f, 0.30f, 255, 0, 0));
      dev_ref.commit();

      CHECK(hidden_after_switch==0, "%s mode-switch min-Hi-Z occluded cluster was NOT culled (tform_count=%d)", fmt_name, hidden_after_switch);
      CHECK(std::memcmp(fb_hiz, fb_ref, sizeof(fb_hiz))==0, "%s mode-switch framebuffer mismatch vs hiz_test=false", fmt_name);
    }
  }
}

int main()
{
  test_clear_depth_hiz_size<depthfmt_uint8>("uint8");
  test_clear_depth_hiz_size<depthfmt_uint16>("uint16");
  test_clear_depth_hiz_size<depthfmt_float32>("float32");

  test_min_hiz_culling<depthfmt_uint8>("uint8");
  test_min_hiz_culling<depthfmt_uint16>("uint16");
  test_min_hiz_culling<depthfmt_float32>("float32");

  if(g_failures)
  {
    std::printf("FAILED: %d check(s) failed.\n", g_failures);
    return 1;
  }
  std::printf("PASS: all Hi-Z tests passed.\n");
  return 0;
}
