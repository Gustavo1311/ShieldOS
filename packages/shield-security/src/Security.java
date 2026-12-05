package com.shield.os.security;

import com.shield.app.ui.Modules;
import com.shield.app.ui.Shell;

/** shield-security: the lock screen of Shield OS. Passwords and fingerprints are checked by the kernel. */
public final class Security implements Modules.Security {
    private final Shell shell;

    public Security(Shell s) { shell = s; }

    @Override
    public Modules.Lock lock(String user) { return new LockScreen(shell, user); }
}
