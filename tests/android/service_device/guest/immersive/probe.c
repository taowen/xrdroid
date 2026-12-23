// Exercise the packaged loader with the actual guest Activity and its VM.
#include <jni.h>
#include <stdio.h>
#include <EGL/egl.h>
#define XR_USE_GRAPHICS_API_OPENGL_ES
#define XR_USE_PLATFORM_ANDROID
#include <openxr/openxr_platform.h>

// Runs on the guest render thread with its own current GLES context.
#include <GLES3/gl3.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    XrSwapchain chain;
    XrSwapchainImageOpenGLESKHR* images;
    uint32_t count;
    GLuint framebuffer;
    XrCompositionLayerQuad quad;
} TestQuad;

typedef struct {
    uint32_t skipped;
    uint32_t submitted;
    XrSessionState state;
    int visible;
} FrameStats;

static XrResult setup_quad(XrSession session, uint32_t count, TestQuad* test) {
    int64_t* formats = calloc(count, sizeof(*formats));
    if (!formats) return XR_ERROR_OUT_OF_MEMORY;
    XrResult result = xrEnumerateSwapchainFormats(session, count, &count, formats);
    int64_t format = 0;
    if (result == XR_SUCCESS) {
        for (uint32_t i = 0; i < count; ++i) {
            if (formats[i] == GL_RGBA8) { format = GL_RGBA8; break; }
            if (formats[i] == GL_SRGB8_ALPHA8) format = GL_SRGB8_ALPHA8;
        }
    }
    free(formats);
    if (result != XR_SUCCESS) return result;
    if (!format) return XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;

    XrReferenceSpaceCreateInfo view = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    view.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    view.poseInReferenceSpace.orientation.w = 1;
    result = xrCreateReferenceSpace(session, &view, &test->quad.space);
    if (result != XR_SUCCESS) return result;

    XrSwapchainCreateInfo info = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.format = format;
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    info.width = info.height = 128;
    info.faceCount = info.arraySize = info.sampleCount = info.mipCount = 1;
    result = xrCreateSwapchain(session, &info, &test->chain);
    if (result != XR_SUCCESS) return result;
    result = xrEnumerateSwapchainImages(test->chain, 0, &test->count, NULL);
    if (result != XR_SUCCESS || !test->count) return result ? result : XR_ERROR_RUNTIME_FAILURE;
    test->images = calloc(test->count, sizeof(*test->images));
    if (!test->images) return XR_ERROR_OUT_OF_MEMORY;
    for (uint32_t i = 0; i < test->count; ++i)
        test->images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR;
    result = xrEnumerateSwapchainImages(test->chain, test->count, &test->count,
                                        (XrSwapchainImageBaseHeader*)test->images);
    if (result != XR_SUCCESS) return result;
    glGenFramebuffers(1, &test->framebuffer);
    test->quad.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
    test->quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    test->quad.subImage.swapchain = test->chain;
    test->quad.subImage.imageRect.extent = (XrExtent2Di){128, 128};
    test->quad.pose.orientation.w = 1;
    test->quad.pose.position.z = -1.5f;
    test->quad.size = (XrExtent2Df){0.25f, 0.25f};
    return test->framebuffer ? XR_SUCCESS : XR_ERROR_RUNTIME_FAILURE;
}

static XrResult draw_quad(TestQuad* test, const char** stage) {
    uint32_t index;
    *stage = "acquire";
    XrResult result = xrAcquireSwapchainImage(test->chain, NULL, &index);
    if (result != XR_SUCCESS) return result;
    *stage = "wait-image";
    XrSwapchainImageWaitInfo wait = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, NULL, 1000000000};
    result = xrWaitSwapchainImage(test->chain, &wait);
    if (result != XR_SUCCESS) return result;
    *stage = "readback";
    GLubyte pixel[4] = {0};
    if (index < test->count) {
        glBindFramebuffer(GL_FRAMEBUFFER, test->framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               test->images[index].image, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
            glClearColor(0.0f, 0.16f, 0.34f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glReadPixels(64, 64, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    const int valid = glGetError() == GL_NO_ERROR && pixel[0] == 0 &&
                      pixel[1] > 0 && pixel[2] > pixel[1] && pixel[3] == 255;
    result = xrReleaseSwapchainImage(test->chain, NULL);
    if (!valid) return XR_ERROR_RUNTIME_FAILURE;
    *stage = "release";
    return result;
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static XrResult check_frames(XrInstance instance, XrSession session, uint32_t formats,
                             FrameStats* stats, const char** stage) {
    TestQuad test = {0};
    *stage = "swapchain";
    XrResult result = setup_quad(session, formats, &test);
    if (result != XR_SUCCESS) goto done;
    int running = 0, exiting = 0;
    const int64_t deadline = now_ms() + 8000;
    while (now_ms() < deadline) {
        XrEventDataBuffer event = {XR_TYPE_EVENT_DATA_BUFFER};
        *stage = "events";
        result = xrPollEvent(instance, &event);
        if (result == XR_SUCCESS) {
            if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
                result = XR_ERROR_INSTANCE_LOST;
                goto done;
            }
            if (event.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) continue;
            const XrEventDataSessionStateChanged* change = (const void*)&event;
            if (change->session != session) continue;
            stats->state = change->state;
            if (change->state == XR_SESSION_STATE_READY && !running) {
                *stage = "begin-session";
                XrSessionBeginInfo begin = {XR_TYPE_SESSION_BEGIN_INFO, NULL,
                                             XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
                result = xrBeginSession(session, &begin);
                if (result != XR_SUCCESS) goto done;
                running = 1;
            } else if (change->state == XR_SESSION_STATE_STOPPING) {
                *stage = "end-session";
                result = xrEndSession(session);
                if (result == XR_SUCCESS && !exiting) result = XR_ERROR_SESSION_NOT_RUNNING;
                goto done;
            } else if (change->state == XR_SESSION_STATE_EXITING ||
                       change->state == XR_SESSION_STATE_LOSS_PENDING) {
                result = XR_ERROR_SESSION_LOST;
                goto done;
            }
            continue;
        }
        if (result != XR_EVENT_UNAVAILABLE) goto done;
        if (!running || exiting) { usleep(5000); continue; }
        *stage = "wait-frame";
        XrFrameState frame = {XR_TYPE_FRAME_STATE};
        result = xrWaitFrame(session, NULL, &frame);
        if (result != XR_SUCCESS) goto done;
        *stage = "begin-frame";
        result = xrBeginFrame(session, NULL);
        if (result != XR_SUCCESS) goto done;
        const XrCompositionLayerBaseHeader* layer = (const void*)&test.quad;
        XrFrameEndInfo end = {XR_TYPE_FRAME_END_INFO};
        end.displayTime = frame.predictedDisplayTime;
        end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        if (frame.shouldRender) {
            result = draw_quad(&test, stage);
            if (result != XR_SUCCESS) {
                xrEndFrame(session, &end);
                goto done;
            }
            end.layerCount = 1;
            end.layers = &layer;
        } else ++stats->skipped;
        *stage = "end-frame";
        result = xrEndFrame(session, &end);
        if (result != XR_SUCCESS) goto done;
        if (end.layerCount) {
            ++stats->submitted;
            if (stats->state == XR_SESSION_STATE_VISIBLE || stats->state == XR_SESSION_STATE_FOCUSED)
                stats->visible = 1;
        }
        if (stats->submitted >= 3 && stats->visible) {
            *stage = "request-exit";
            result = xrRequestExitSession(session);
            if (result != XR_SUCCESS) goto done;
            exiting = 1;
        }
    }
    *stage = exiting ? "stopping" : running ? "visible-frame" : "ready";
    result = XR_TIMEOUT_EXPIRED;
done:
    if (test.framebuffer) glDeleteFramebuffers(1, &test.framebuffer);
    if (test.chain) xrDestroySwapchain(test.chain);
    if (test.quad.space) xrDestroySpace(test.quad.space);
    free(test.images);
    return result;
}

// A short-lived ES3 pbuffer keeps this probe independent of the host surface.
// Do not replace a current context or terminate Android's shared display.
static XrResult check_session(XrInstance instance, XrSystemId system,
                              const char** stage, uint32_t* formats, FrameStats* stats) {
    *stage = "requirements";
    PFN_xrVoidFunction function = NULL;
    XrResult result = xrGetInstanceProcAddr(instance, "xrGetOpenGLESGraphicsRequirementsKHR", &function);
    if (XR_FAILED(result)) return result;
    if (!function) return XR_ERROR_FUNCTION_UNSUPPORTED;
    XrGraphicsRequirementsOpenGLESKHR requirements = {XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    result = ((PFN_xrGetOpenGLESGraphicsRequirementsKHR)function)(instance, system, &requirements);
    if (XR_FAILED(result)) return result;

    *stage = "egl";
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLConfig config;
    EGLint count = 0;
    const EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
    const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const EGLint size[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    if (eglGetCurrentContext() != EGL_NO_CONTEXT || !eglInitialize(display, NULL, NULL)
            || !eglChooseConfig(display, attrs, &config, 1, &count) || !count)
        return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
    if (context == EGL_NO_CONTEXT) return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    EGLSurface surface = eglCreatePbufferSurface(display, config, size);
    result = XR_ERROR_GRAPHICS_DEVICE_INVALID;
    if (surface != EGL_NO_SURFACE && eglMakeCurrent(display, surface, surface, context)) {
        *stage = "session";
        XrGraphicsBindingOpenGLESAndroidKHR binding = {
            XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, NULL, display, config, context};
        XrSessionCreateInfo info = {XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system};
        XrSession session = XR_NULL_HANDLE;
        result = xrCreateSession(instance, &info, &session);
        if (XR_SUCCEEDED(result)) {
            *stage = "formats";
            result = xrEnumerateSwapchainFormats(session, 0, formats, NULL);
            if (XR_SUCCEEDED(result) && !*formats) result = XR_ERROR_RUNTIME_FAILURE;
            if (result == XR_SUCCESS)
                result = check_frames(instance, session, *formats, stats, stage);
            XrResult destroyed = xrDestroySession(session);
            if (result == XR_SUCCESS) {
                *stage = "destroy-session";
                result = destroyed;
            }
        }
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
    eglDestroyContext(display, context);
    return result;
}

JNIEXPORT jstring JNICALL Java_com_xrdroid_fixture_Immersive_probe(JNIEnv* env, jobject activity) {
    FrameStats stats = {0};
    JavaVM* vm = NULL;
    if ((*env)->GetJavaVM(env, &vm) != JNI_OK) return (*env)->NewStringUTF(env, "no VM");
    PFN_xrVoidFunction function = NULL;
    XrInstance instance = XR_NULL_HANDLE;
    const char* stage = "resolve";
    char message[384];
    XrResult result = xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", &function);
    if (XR_FAILED(result) || !function) goto failed;
    XrLoaderInitInfoAndroidKHR init = {XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR, NULL, vm, activity};
    stage = "initialize";
    result = ((PFN_xrInitializeLoaderKHR)function)((const XrLoaderInitInfoBaseHeaderKHR*)&init);
    if (XR_FAILED(result)) goto failed;

    XrInstanceCreateInfoAndroidKHR android = {XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR, NULL, vm, activity};
    const char* extensions[] = {XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
                                XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME};
    XrInstanceCreateInfo info = {XR_TYPE_INSTANCE_CREATE_INFO};
    info.next = &android;
    info.enabledExtensionCount = 2;
    info.enabledExtensionNames = extensions;
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    snprintf(info.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "XRDroid fixture");
    stage = "create";
    result = xrCreateInstance(&info, &instance);
    if (XR_FAILED(result)) goto failed;
    XrInstanceProperties properties = {XR_TYPE_INSTANCE_PROPERTIES};
    stage = "runtime";
    result = xrGetInstanceProperties(instance, &properties);
    if (XR_FAILED(result)) goto failed;
    XrSystemGetInfo query = {XR_TYPE_SYSTEM_GET_INFO, NULL, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    XrSystemId id = XR_NULL_SYSTEM_ID;
    stage = "headset";
    result = xrGetSystem(instance, &query, &id);
    if (XR_FAILED(result) || id == XR_NULL_SYSTEM_ID) goto failed;
    XrSystemProperties system = {XR_TYPE_SYSTEM_PROPERTIES};
    stage = "properties";
    result = xrGetSystemProperties(instance, id, &system);
    if (XR_FAILED(result)) goto failed;
    uint32_t formats = 0;
    result = check_session(instance, id, &stage, &formats, &stats);
    if (result != XR_SUCCESS) goto failed;
    stage = "destroy";
    result = xrDestroyInstance(instance);
    instance = XR_NULL_HANDLE;
    if (XR_FAILED(result)) goto failed;
    snprintf(message, sizeof(message), "openxr/%s/%s/formats=%u/submitted=%u/skipped=%u/visible=%d",
             properties.runtimeName, system.systemName, formats, stats.submitted, stats.skipped, stats.visible);
    return (*env)->NewStringUTF(env, message);
failed:
    if (instance != XR_NULL_HANDLE) xrDestroyInstance(instance);
    snprintf(message, sizeof(message), "failed/%s/%d/state=%d/submitted=%u/skipped=%u",
             stage, result, stats.state, stats.submitted, stats.skipped);
    return (*env)->NewStringUTF(env, message);
}
