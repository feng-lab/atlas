#version 450
#extension GL_GOOGLE_include_directive : require
#include "volume_projection.glslinc"

// Each color target holds four consecutive brick IDs. Keep the fragment
// interface and the traversal limit in sync with the leased target count.
#ifndef ATLAS_BLOCK_ID_ATTACHMENTS
#define ATLAS_BLOCK_ID_ATTACHMENTS 8
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS < 1 || ATLAS_BLOCK_ID_ATTACHMENTS > 8
#error Invalid block ID attachment count
#endif
const int IDS_PER_RAY = 4 * ATLAS_BLOCK_ID_ATTACHMENTS;

layout(location = 0) out uvec4 FragData0;
#if ATLAS_BLOCK_ID_ATTACHMENTS > 1
layout(location = 1) out uvec4 FragData1;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 2
layout(location = 2) out uvec4 FragData2;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 3
layout(location = 3) out uvec4 FragData3;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 4
layout(location = 4) out uvec4 FragData4;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 5
layout(location = 5) out uvec4 FragData5;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 6
layout(location = 6) out uvec4 FragData6;
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 7
layout(location = 7) out uvec4 FragData7;
#endif

#include "include/raycaster_common.glslinc"

uint missBlockIDs[IDS_PER_RAY];

void atlasRecordBlockID(int index, uint blockID)
{
  missBlockIDs[index] = blockID;
}

// Set to 1 to dump diagnostic values instead of block IDs.
#ifndef BLOCKID_DEBUG_ZE_DUMP
#define BLOCKID_DEBUG_ZE_DUMP 0
#endif
#define ATLAS_PAGE_DIRECTORY atlas_bindlessUSampler3DNearest(rp.page_directory)
#define ATLAS_PAGE_TABLE atlas_bindlessUSampler3DNearest(rp.page_table_cache)
#include "include/block_id_discovery.glslinc"

void main()
{
  for (int i = 0; i < IDS_PER_RAY; ++i) missBlockIDs[i] = 0u;
  float currentRayLength = rp.first_round != 0u ? 0.0 :
    texelFetch(atlas_bindlessSampler2DNearest(rp.last_ray_depth_tex), ivec2(gl_FragCoord.xy), 0).x;
  if (!atlasDiscoverBlockIDs(gl_FragCoord.xy, currentRayLength, IDS_PER_RAY)) {
    discard;
  }

  FragData0 = uvec4(missBlockIDs[0], missBlockIDs[1], missBlockIDs[2], missBlockIDs[3]);
#if ATLAS_BLOCK_ID_ATTACHMENTS > 1
  FragData1 = uvec4(missBlockIDs[4], missBlockIDs[5], missBlockIDs[6], missBlockIDs[7]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 2
  FragData2 = uvec4(missBlockIDs[8], missBlockIDs[9], missBlockIDs[10], missBlockIDs[11]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 3
  FragData3 = uvec4(missBlockIDs[12], missBlockIDs[13], missBlockIDs[14], missBlockIDs[15]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 4
  FragData4 = uvec4(missBlockIDs[16], missBlockIDs[17], missBlockIDs[18], missBlockIDs[19]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 5
  FragData5 = uvec4(missBlockIDs[20], missBlockIDs[21], missBlockIDs[22], missBlockIDs[23]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 6
  FragData6 = uvec4(missBlockIDs[24], missBlockIDs[25], missBlockIDs[26], missBlockIDs[27]);
#endif
#if ATLAS_BLOCK_ID_ATTACHMENTS > 7
  FragData7 = uvec4(missBlockIDs[28], missBlockIDs[29], missBlockIDs[30], missBlockIDs[31]);
#endif
}
