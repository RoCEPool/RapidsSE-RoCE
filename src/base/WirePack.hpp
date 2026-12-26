/*============================================================================*/
/* WirePack.hpp -- a row buffer (Pds) packed for the way to another node      */
/*============================================================================*/
#pragma once

#include <stddef.h>

// The live parts of a row buffer: the strings at its front and, at its back,
// the blocks of the rows (skip list node, key, row header, cells), all of
// nStride bytes, the newest first. What is not needed for the copy to be the
// same buffer to every reader is not kept: the links of the node on the levels
// that a block is not on, and the padding. See doc/design/wire-pack.md.
namespace WIREPACK
{
  struct Shape
  {
    size_t nFront;               // bytes of strings
    size_t nBack;                // bytes from the first block to the end of the buffer
    size_t iBack;                // where the first block is in the buffer (links are offsets / 16)
    size_t nStride;              // bytes a block
    size_t nBlocks;              // whole blocks, the two roots last
  };
  bool bUsable(const Shape& rShape);

  // room that nPack may need
  size_t nBound(const Shape& rShape);

  // the bytes written to pOut
  size_t nPack(const Shape& rShape, const unsigned char* pFront, const unsigned char* pBack, unsigned char* pOut);

  // false: pIn does not hold what nPack wrote for this shape
  bool bUnpack(const Shape& rShape, const unsigned char* pIn, size_t nIn, unsigned char* pFront, unsigned char* pBack);
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
