#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <setjmp.h>

// jpeglib.h may require stdio.h to be included first.
#include <stdio.h>
#include "jpeglib.h"
#include "jerror.h" // Explicitly include for JERR_* macros.

#include "public/fpdf_jpeg.h"

namespace {

// A buffer for holding the output JPEG data.
// It's managed by libjpeg's destination manager callbacks.
struct MemDestMgr {
  // Public part of the manager. MUST be the first field.
  jpeg_destination_mgr pub;
  uint8_t* data = nullptr;
  size_t size = 0;
  size_t cap = 0;
};

// Custom error handler for libjpeg to use with setjmp/longjmp.
struct JpegErrorMgr {
  // Public part. MUST be the first field.
  jpeg_error_mgr pub;
  jmp_buf setjmp_buffer;
};

// Custom error exit routine for libjpeg.
void JpegErrorExit(j_common_ptr cinfo) {
  JpegErrorMgr* err = reinterpret_cast<JpegErrorMgr*>(cinfo->err);
  // Return control to the setjmp point.
  longjmp(err->setjmp_buffer, 1);
}

// The following three functions are callbacks for our custom destination manager.

// 1. Called before compression starts to prepare the buffer.
void InitDestination(j_compress_ptr cinfo) {
  MemDestMgr* dest = reinterpret_cast<MemDestMgr*>(cinfo->dest);
  dest->cap = 8192; // Initial buffer capacity.
  dest->data = static_cast<uint8_t*>(malloc(dest->cap));
  if (!dest->data) {
    ERREXIT(cinfo, JERR_OUT_OF_MEMORY);
  }
  dest->pub.next_output_byte = dest->data;
  dest->pub.free_in_buffer = dest->cap;
  dest->size = 0;
}

// 2. Called by libjpeg when its output buffer is full.
boolean EmptyOutputBuffer(j_compress_ptr cinfo) {
  MemDestMgr* dest = reinterpret_cast<MemDestMgr*>(cinfo->dest);
  size_t old_cap = dest->cap;
  size_t new_cap = old_cap * 2; // Double the buffer size.
  uint8_t* new_data = static_cast<uint8_t*>(realloc(dest->data, new_cap));
  if (!new_data) {
    ERREXIT(cinfo, JERR_OUT_OF_MEMORY);
  }
  dest->data = new_data;
  dest->cap = new_cap;
  dest->pub.next_output_byte = dest->data + old_cap;
  dest->pub.free_in_buffer = dest->cap - old_cap;
  return TRUE;
}

// 3. Called after compression is finished to finalize the buffer.
void TermDestination(j_compress_ptr cinfo) {
  MemDestMgr* dest = reinterpret_cast<MemDestMgr*>(cinfo->dest);
  dest->size = dest->cap - dest->pub.free_in_buffer;
}

// Helper to attach our custom destination manager to libjpeg.
void JpegMemDest(j_compress_ptr cinfo, MemDestMgr* dest) {
  cinfo->dest = reinterpret_cast<jpeg_destination_mgr*>(dest);
  dest->pub.init_destination = InitDestination;
  dest->pub.empty_output_buffer = EmptyOutputBuffer;
  dest->pub.term_destination = TermDestination;
}

// Clamp helper to keep quality value within the valid [0, 100] range.
static inline int ClampQuality(int q) {
  return q < 0 ? 0 : (q > 100 ? 100 : q);
}

bool SetChromaSubsampling(jpeg_compress_struct* cinfo,
                          EPDF_JPEG_SUBSAMPLING subsampling) {
  if (subsampling == EPDF_JPEG_SUBSAMPLING_DEFAULT)
    return true;
  if (cinfo->jpeg_color_space != JCS_YCbCr || cinfo->num_components != 3)
    return false;

  int y_horizontal = 1;
  int y_vertical = 1;
  switch (subsampling) {
    case EPDF_JPEG_SUBSAMPLING_444:
      break;
    case EPDF_JPEG_SUBSAMPLING_422:
      y_horizontal = 2;
      break;
    case EPDF_JPEG_SUBSAMPLING_420:
      y_horizontal = 2;
      y_vertical = 2;
      break;
    default:
      return false;
  }

  cinfo->comp_info[0].h_samp_factor = y_horizontal;
  cinfo->comp_info[0].v_samp_factor = y_vertical;
  for (int component = 1; component < 3; ++component) {
    cinfo->comp_info[component].h_samp_factor = 1;
    cinfo->comp_info[component].v_samp_factor = 1;
  }
  return true;
}

// Common helper to compress an image buffer to JPEG.
size_t EPDF_JPEG_EncodeCommon(const uint8_t* buffer,
                              int width,
                              int height,
                              int stride,
                              int quality,
                              int input_components,
                              J_COLOR_SPACE color_space,
                              EPDF_JPEG_SUBSAMPLING subsampling,
                              uint8_t** out_ptr) {
  if (!buffer || !out_ptr || width <= 0 || height <= 0 || stride <= 0)
    return 0;
  *out_ptr = nullptr;

  jpeg_compress_struct cinfo;
  JpegErrorMgr jerr;
  MemDestMgr dest_mgr;
  cinfo.err = jpeg_std_error(&jerr.pub);
  jerr.pub.error_exit = JpegErrorExit;

  // Establish the setjmp return context for handling errors.
  if (setjmp(jerr.setjmp_buffer)) {
    jpeg_destroy_compress(&cinfo);
    free(dest_mgr.data);
    return 0;
  }

  jpeg_create_compress(&cinfo);
  JpegMemDest(&cinfo, &dest_mgr);

  cinfo.image_width = width;
  cinfo.image_height = height;
  cinfo.input_components = input_components;
  cinfo.in_color_space = color_space;

  jpeg_set_defaults(&cinfo);
  if (!SetChromaSubsampling(&cinfo, subsampling)) {
    jpeg_destroy_compress(&cinfo);
    return 0;
  }
  jpeg_set_quality(&cinfo, ClampQuality(quality), TRUE);

  jpeg_start_compress(&cinfo, TRUE);

  while (cinfo.next_scanline < cinfo.image_height) {
    JSAMPROW row = const_cast<uint8_t*>(buffer) + cinfo.next_scanline * stride;
    jpeg_write_scanlines(&cinfo, &row, 1);
  }

  jpeg_finish_compress(&cinfo);
  jpeg_destroy_compress(&cinfo);

  if (dest_mgr.size == 0) {
    free(dest_mgr.data);
    return 0;
  }

  // Success!
  *out_ptr = dest_mgr.data; // Pass ownership to the caller.
  return dest_mgr.size;
}

}  // namespace

extern "C" size_t EPDF_JPEG_EncodeRGBA(uint8_t* rgba,
                                       int width,
                                       int height,
                                       int stride,
                                       int quality,
                                       uint8_t** out_ptr) {
  return EPDF_JPEG_EncodeCommon(
      rgba, width, height, stride, quality, 4, JCS_EXT_RGBX,
      EPDF_JPEG_SUBSAMPLING_DEFAULT, out_ptr);
}

extern "C" size_t EPDF_JPEG_EncodeRGBAWithSubsampling(
    uint8_t* rgba,
    int width,
    int height,
    int stride,
    int quality,
    EPDF_JPEG_SUBSAMPLING subsampling,
    uint8_t** out_ptr) {
  if (!out_ptr)
    return 0;
  *out_ptr = nullptr;
  return EPDF_JPEG_EncodeCommon(rgba, width, height, stride, quality, 4,
                                JCS_EXT_RGBX, subsampling, out_ptr);
}

extern "C" size_t EPDF_JPEG_EncodeBGRA(uint8_t* bgra,
                                       int width,
                                       int height,
                                       int stride,
                                       int quality,
                                       uint8_t** out_ptr) {
  return EPDF_JPEG_EncodeCommon(
      bgra, width, height, stride, quality, 4, JCS_EXT_BGRX,
      EPDF_JPEG_SUBSAMPLING_DEFAULT, out_ptr);
}

extern "C" size_t EPDF_JPEG_EncodeBitmap(FPDF_BITMAP bitmap,
                                         int quality,
                                         uint8_t** out_ptr) {
  if (!bitmap || !out_ptr)
    return 0;
  *out_ptr = nullptr;

  int format = FPDFBitmap_GetFormat(bitmap);
  int width = FPDFBitmap_GetWidth(bitmap);
  int height = FPDFBitmap_GetHeight(bitmap);
  int stride = FPDFBitmap_GetStride(bitmap);
  uint8_t* buffer = static_cast<uint8_t*>(FPDFBitmap_GetBuffer(bitmap));

  if (width <= 0 || height <= 0 || stride <= 0 || !buffer)
    return 0;

  int input_components = 0;
  J_COLOR_SPACE color_space = JCS_UNKNOWN;

  if (format == 1) { // FPDFBitmap_Gray
    input_components = 1;
    color_space = JCS_GRAYSCALE;
  } else if (format == 2) { // FPDFBitmap_BGR
    input_components = 3;
    color_space = JCS_EXT_BGR;
  } else if (format == 3) { // FPDFBitmap_BGRx
    input_components = 4;
    color_space = JCS_EXT_BGRX;
  } else if (format == 4) { // FPDFBitmap_BGRA
    input_components = 4;
    color_space = JCS_EXT_BGRX;
  } else {
    // Unsupported formats (e.g. palette formats)
    return 0;
  }

  return EPDF_JPEG_EncodeCommon(
      buffer, width, height, stride, quality, input_components, color_space,
      EPDF_JPEG_SUBSAMPLING_DEFAULT, out_ptr);
}
