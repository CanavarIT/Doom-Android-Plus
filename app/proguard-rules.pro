# methods called from native code through JNI
-keep class com.deckart.doom.DoomActivity {
    public void askSaveName(java.lang.String);
    public java.lang.String pollSaveName();
}
