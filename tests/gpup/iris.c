// SPDX-License-Identifier: MIT
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <gbm.h>
#include <stdio.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#define CHECK(x)                                                                               \
   do {                                                                                        \
      if (!(x)) {                                                                              \
         fprintf(stderr, "failed at %d EGL=%x GL=%x\n", __LINE__, eglGetError(),               \
                 glGetError());                                                                \
         return 1;                                                                             \
      }                                                                                        \
   } while (0)
int main(void)
{
   int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
   CHECK(fd >= 0);
   struct gbm_device *gb = gbm_create_device(fd);
   CHECK(gb);
   fprintf(stderr, "gbm=%s\n", gbm_device_get_backend_name(gb));
   EGLDisplay d = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, gb, NULL);
   CHECK(d);
   CHECK(eglInitialize(d, NULL, NULL));
   EGLint a[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
   EGLContext ctx = eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, a);
   CHECK(ctx);
   CHECK(eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx));
   const char *r = (const char *)glGetString(GL_RENDERER);
   fprintf(stderr, "renderer=%s\n", r);
   CHECK(r && strstr(r, "Intel"));
   GLuint tex, fb;
   glGenTextures(1, &tex);
   glBindTexture(GL_TEXTURE_2D, tex);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 128, 128);
   glGenFramebuffers(1, &fb);
   glBindFramebuffer(GL_FRAMEBUFFER, fb);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
   CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
   glViewport(0, 0, 128, 128);
   glClearColor(0, 0, 1, 1);
   glClear(GL_COLOR_BUFFER_BIT);
   uint8_t pixels[128 * 128 * 4];
   glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
   CHECK(!glGetError());
   CHECK(pixels[2] == 255 && !pixels[0] && !pixels[1]);
   fprintf(stderr, "color readback OK\n");
   {
      GLuint p = glCreateProgram();
      const char *src[] = {
          "#version 300 es\nvoid "
          "main(){gl_Position=vec4(vec2(gl_VertexID==1?3.:-1.,gl_VertexID==2?3.:-1.),0.,1.);}",
          "#version 300 es\nprecision highp float;out vec4 c;void "
          "main(){c=vec4(gl_FragCoord.x>64.?1.:0.,gl_FragCoord.y>64.?1.:0.,0.,1.);}"};
      for (int i = 0; i < 2; i++) {
         GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
         glShaderSource(s, 1, &src[i], NULL);
         glCompileShader(s);
         GLint done = 0;
         glGetShaderiv(s, GL_COMPILE_STATUS, &done);
         CHECK(done);
         glAttachShader(p, s);
         glDeleteShader(s);
      }
      glLinkProgram(p);
      GLint done = 0;
      glGetProgramiv(p, GL_LINK_STATUS, &done);
      CHECK(done);
      glUseProgram(p);
      for (unsigned j = 0; j < 100; j++) {
         glClear(GL_COLOR_BUFFER_BIT);
         glDrawArrays(GL_TRIANGLES, 0, 3);
         glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
         CHECK(!glGetError());
         for (int i = 0; i < 128 * 128; i++)
            CHECK(pixels[4 * i] == (i % 128 >= 64 ? 255 : 0) &&
                  pixels[4 * i + 1] == (i / 128 >= 64 ? 255 : 0) && !pixels[4 * i + 2] &&
                  pixels[4 * i + 3] == 255);
      }
      fprintf(stderr, "shader + draw OK 100x16384 pixels\n");
      glDeleteProgram(p);
   }
   glDeleteFramebuffers(1, &fb);
   glDeleteTextures(1, &tex);
   eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   eglDestroyContext(d, ctx);
   eglTerminate(d);
   gbm_device_destroy(gb);
   close(fd);
   return 0;
}
