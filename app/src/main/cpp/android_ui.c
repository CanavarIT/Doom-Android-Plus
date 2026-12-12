#include <stdio.h>
#include <jni.h>
#include <android/native_activity.h>

#include "android_ui.h"

static JNIEnv *Attach(void)
{
    JNIEnv *env = NULL;
    JavaVM *vm = Android_GetActivity()->vm;

    if ((*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK)
        return NULL;
    return env;
}

static void Detach(void)
{
    JavaVM *vm = Android_GetActivity()->vm;
    (*vm)->DetachCurrentThread(vm);
}

void Android_AskSaveName(const char *initial)
{
    JNIEnv *env = Attach();
    if (env == NULL) return;

    jobject activity = Android_GetActivity()->clazz;
    jclass cls = (*env)->GetObjectClass(env, activity);
    jmethodID method = (*env)->GetMethodID(env, cls, "askSaveName", "(Ljava/lang/String;)V");
    jstring text = (*env)->NewStringUTF(env, initial);

    (*env)->CallVoidMethod(env, activity, method, text);
    Detach();
}

int Android_PollSaveName(char *name, int size)
{
    int status = 0;
    JNIEnv *env = Attach();
    if (env == NULL) return -1;

    jobject activity = Android_GetActivity()->clazz;
    jclass cls = (*env)->GetObjectClass(env, activity);
    jmethodID method = (*env)->GetMethodID(env, cls, "pollSaveName", "()Ljava/lang/String;");
    jstring result = (jstring) (*env)->CallObjectMethod(env, activity, method);

    if (result != NULL)
    {
        const char *chars = (*env)->GetStringUTFChars(env, result, NULL);

        // "\n" cannot be typed in a single line field, it marks "cancel"
        if (chars[0] == '\n')
            status = -1;
        else
        {
            snprintf(name, size, "%s", chars);
            status = 1;
        }
        (*env)->ReleaseStringUTFChars(env, result, chars);
    }

    Detach();
    return status;
}
