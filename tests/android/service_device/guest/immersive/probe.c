// Exercise the packaged loader with the actual guest Activity and its VM.
#include <jni.h>
#include <stdio.h>
#include <EGL/egl.h>
#define XR_USE_GRAPHICS_API_OPENGL_ES
#define XR_USE_PLATFORM_ANDROID
#include <openxr/openxr_platform.h>

// A short-lived ES3 pbuffer keeps this probe independent of the host surface.
// Do not replace a current context or terminate Android's shared display.
static XrResult check_session(XrInstance instance, XrSystemId system,
                              const char** stage, uint32_t* formats) {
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
            XrResult destroyed = xrDestroySession(session);
            if (XR_SUCCEEDED(result)) {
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
    result = check_session(instance, id, &stage, &formats);
    if (XR_FAILED(result)) goto failed;
    stage = "destroy";
    result = xrDestroyInstance(instance);
    instance = XR_NULL_HANDLE;
    if (XR_FAILED(result)) goto failed;
    snprintf(message, sizeof(message), "openxr/%s/%s/formats=%u", properties.runtimeName, system.systemName, formats);
    return (*env)->NewStringUTF(env, message);
failed:
    if (instance != XR_NULL_HANDLE) xrDestroyInstance(instance);
    snprintf(message, sizeof(message), "failed/%s/%d", stage, result);
    return (*env)->NewStringUTF(env, message);
}
