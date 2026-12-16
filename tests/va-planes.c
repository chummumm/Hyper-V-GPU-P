// SPDX-License-Identifier: MIT
// Exercise independent plane uploads and contiguous VA mappings on the same surface.
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drm.h>

#define CHECK(call) do {                                         \
   VAStatus status = (call);                                     \
   if (status != VA_STATUS_SUCCESS) {                            \
      fprintf(stderr, "%s failed (%s)\n", #call, vaErrorStr(status)); \
      exit(EXIT_FAILURE);                                        \
   }                                                             \
} while (0)

static unsigned
pattern(void *data, const VAImage *image, unsigned plane, unsigned frame,
        unsigned width, unsigned height, int write_pixels)
{
   const int ten = image->format.fourcc == VA_FOURCC_P010;
   const unsigned bytes = ten ? 2 : 1;
   const unsigned rows = height >> plane;
   const unsigned pitch = image->pitches[plane];
   const unsigned offset = image->offsets[plane];
   if (image->num_planes != 2 || pitch < width * bytes ||
       offset + (uint64_t)(rows - 1) * pitch + width * bytes > image->data_size) {
      fprintf(stderr, "Unexpected image layout\n");
      exit(EXIT_FAILURE);
   }

   unsigned differences = 0;
   for (unsigned y = 0; y < rows; y++) {
      uint8_t *row = (uint8_t *)data + offset + (size_t)y * pitch;
      for (unsigned x = 0; x < width; x++) {
         unsigned sample = 7 + 7 * x + 33 * y + 85 * plane + 59 * frame;
         if (ten) {
            uint16_t value = (uint16_t)((sample & 1023) << 6);
            if (write_pixels)
               memcpy(row + 2 * x, &value, sizeof(value));
            else
               differences += memcmp(row + 2 * x, &value, sizeof(value)) != 0;
         } else if (write_pixels) {
            row[x] = (uint8_t)sample;
         } else {
            differences += row[x] != (uint8_t)sample;
         }
      }
   }
   return differences;
}

static int
roundtrip(VADisplay display, unsigned w, unsigned h, int ten)
{
   VAImageFormat format = {
      .fourcc = ten ? VA_FOURCC_P010 : VA_FOURCC_NV12,
      .byte_order = VA_LSB_FIRST,
      .bits_per_pixel = ten ? 24 : 12,
   };
   VASurfaceAttrib attrib = {
      .type = VASurfaceAttribPixelFormat,
      .flags = VA_SURFACE_ATTRIB_SETTABLE,
      .value = { .type = VAGenericValueTypeInteger, .value.i = format.fourcc },
   };
   VASurfaceID surface;
   CHECK(vaCreateSurfaces(display, ten ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420,
                          w, h, &surface, 1, &attrib, 1));
   int failed = 0;
   for (unsigned frame = 0; frame < 4; frame++) {
      const int derived = frame % 2;
      VAImage input, output;
      if (derived)
         CHECK(vaDeriveImage(display, surface, &input));
      else
         CHECK(vaCreateImage(display, &format, w, h, &input));
      if (input.format.fourcc != format.fourcc) {
         fprintf(stderr, "Unexpected upload format\n");
         exit(EXIT_FAILURE);
      }

      void *data;
      CHECK(vaMapBuffer(display, input.buf, &data));
      for (unsigned p = 0; p < 2; p++)
         pattern(data, &input, p, frame, w, h, 1);
      CHECK(vaUnmapBuffer(display, input.buf));
      if (!derived)
         CHECK(vaPutImage(display, surface, input.image_id, 0, 0, w, h, 0, 0, w, h));
      CHECK(vaDestroyImage(display, input.image_id));
      CHECK(vaSyncSurface(display, surface));

      CHECK(vaCreateImage(display, &format, w, h, &output));
      CHECK(vaGetImage(display, surface, 0, 0, w, h, output.image_id));
      CHECK(vaMapBuffer(display, output.buf, &data));
      for (unsigned p = 0; p < 2; p++) {
         unsigned diff = pattern(data, &output, p, frame, w, h, 0);
         if (diff) {
            fprintf(stderr, "%s %ux%u %s frame=%u %s mismatches=%u\n",
                    ten ? "P010" : "NV12", w, h, derived ? "derive" : "put",
                    frame, p ? "UV" : "Y", diff);
            failed = 1;
         }
      }
      CHECK(vaUnmapBuffer(display, output.buf));
      CHECK(vaDestroyImage(display, output.image_id));
   }
   CHECK(vaDestroySurfaces(display, &surface, 1));
   return failed;
}

int main(int argc, char **argv)
{
   if (argc != 2) {
      fprintf(stderr, "Usage: %s /dev/dri/renderD...\n", argv[0]);
      return EXIT_FAILURE;
   }
   int fd = open(argv[1], O_RDWR);
   if (fd < 0) {
      perror("open render node");
      return EXIT_FAILURE;
   }
   VADisplay display = vaGetDisplayDRM(fd);
   int major, minor;
   CHECK(vaInitialize(display, &major, &minor));
   printf("VA %d.%d %s\n", major, minor, vaQueryVendorString(display));
   const unsigned sizes[][2] = {
      {128, 64}, {256, 128}, {320, 180}, {854, 480}, {1280, 720},
      {1366, 768}, {1920, 1080}, {3840, 2160},
   };
   unsigned cases = 0, failed = 0;
   for (int ten = 0; ten < 2; ten++) {
      for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
         failed += roundtrip(display, sizes[i][0], sizes[i][1], ten);
         cases++;
      }
   }
   CHECK(vaTerminate(display));
   close(fd);
   printf("NV12 and P010, %u frames, %u/%u cases passed\n",
          cases * 4, cases - failed, cases);
   return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
