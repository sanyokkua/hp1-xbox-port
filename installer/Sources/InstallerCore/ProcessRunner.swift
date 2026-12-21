// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation

/// Runs one program in its own process group, hands stdout and stderr to callbacks line by line,
/// and can stop the whole group: SIGTERM, then SIGKILL after a grace time.
public final class ProcessRunner {
    public enum RunError: Error { case cannotStart(Int32) }

    private let lock = NSLock()
    private var pid: pid_t = 0
    private var running = false
    private var stopWanted = false
    private var killCancelled = false
    private let grace: Double

    public init(graceSeconds: Double = 5) { grace = graceSeconds }

    /// Blocks until the program has exited and all output has been delivered. Returns the exit code
    /// (128 + signal when it was killed). `onStdout` runs on the calling thread, `onStderr` on another.
    public func run(executable: String, arguments: [String] = [], environment: [String: String],
                    workingDirectory: String? = nil,
                    onStdout: (String) -> Void, onStderr: @escaping (String) -> Void = { _ in }) throws -> Int32 {
        var outPipe: [Int32] = [0, 0], errPipe: [Int32] = [0, 0]
        guard pipe(&outPipe) == 0, pipe(&errPipe) == 0 else { throw RunError.cannotStart(errno) }

        var actions: posix_spawn_file_actions_t? = nil
        posix_spawn_file_actions_init(&actions)
        defer { posix_spawn_file_actions_destroy(&actions) }
        posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0)
        posix_spawn_file_actions_adddup2(&actions, outPipe[1], 1)
        posix_spawn_file_actions_adddup2(&actions, errPipe[1], 2)
        for fd in outPipe + errPipe { posix_spawn_file_actions_addclose(&actions, fd) }
        if let dir = workingDirectory { posix_spawn_file_actions_addchdir_np(&actions, dir) }

        var attr: posix_spawnattr_t? = nil
        posix_spawnattr_init(&attr)
        defer { posix_spawnattr_destroy(&attr) }
        // a new group led by the child, with default signal handling (the parent may ignore or block some)
        posix_spawnattr_setflags(&attr, Int16(POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK))
        posix_spawnattr_setpgroup(&attr, 0)
        var allSignals = sigset_t(), noSignals = sigset_t()
        sigfillset(&allSignals); sigemptyset(&noSignals)
        posix_spawnattr_setsigdefault(&attr, &allSignals)
        posix_spawnattr_setsigmask(&attr, &noSignals)

        let argv = ([executable] + arguments).map { strdup($0) } + [nil]
        let envp = environment.map { strdup("\($0.key)=\($0.value)") } + [nil]
        defer { argv.forEach { free($0) }; envp.forEach { free($0) } }

        var child: pid_t = 0
        let rc = posix_spawn(&child, executable, &actions, &attr, argv, envp)
        close(outPipe[1]); close(errPipe[1])
        guard rc == 0 else { close(outPipe[0]); close(errPipe[0]); throw RunError.cannotStart(rc) }
        lock.lock(); pid = child; running = true
        if stopWanted { terminateGroup(child) }      // stop() came before the spawn: do not lose it
        lock.unlock()

        let errDone = DispatchSemaphore(value: 0)
        let errFD = errPipe[0]
        Thread.detachNewThread {
            ProcessRunner.readLines(errFD, onStderr)
            errDone.signal()
        }
        ProcessRunner.readLines(outPipe[0], onStdout)

        var status: Int32 = 0
        while waitpid(child, &status, 0) < 0 && errno == EINTR {}
        lock.lock(); running = false; lock.unlock()
        errDone.wait()
        reapGroup(child)
        return (status & 0x7f) == 0 ? (status >> 8) & 0xff : 128 + (status & 0x7f)
    }

    /// Safe to call from any thread, any time (also before `run`). SIGTERM to the group now, SIGKILL after the grace time.
    public func stop() {
        lock.lock(); defer { lock.unlock() }
        stopWanted = true
        if running, pid > 0 { terminateGroup(pid) }
    }

    /// Calls off the SIGKILL a `stop()` would send after the grace time: the program ignores SIGTERM on purpose now
    /// (an install script's last step) and must run to its end. Safe from any thread.
    public func cancelKill() {
        lock.lock(); killCancelled = true; lock.unlock()
    }

    /// Lock held. The group id is the child's pid; it stays valid while any member lives.
    private func terminateGroup(_ pgid: pid_t) {
        kill(-pgid, SIGTERM)
        let wait = grace   // its own thread: the shared Dispatch pool can be busy for seconds
        Thread.detachNewThread { [self] in
            Thread.sleep(forTimeInterval: wait)
            lock.lock(); defer { lock.unlock() }   // under the lock: cancelKill() either comes first or not at all
            if !killCancelled, running, kill(-pgid, 0) == 0 { kill(-pgid, SIGKILL) }
        }
    }

    /// After the direct child is gone: nothing of its group may outlive `run`, so a rollback never races a
    /// straggler. SIGTERM, wait up to the grace time, then SIGKILL.
    private func reapGroup(_ pgid: pid_t) {
        guard kill(-pgid, 0) == 0 else { return }
        kill(-pgid, SIGTERM)
        let deadline = Date().addingTimeInterval(grace)
        while kill(-pgid, 0) == 0, Date() < deadline { usleep(20_000) }
        if kill(-pgid, 0) == 0 {
            kill(-pgid, SIGKILL)
            for _ in 0..<100 where kill(-pgid, 0) == 0 { usleep(20_000) }
        }
    }

    private static func readLines(_ fd: Int32, _ emit: (String) -> Void) {
        defer { close(fd) }
        var pending = Data()
        var buf = [UInt8](repeating: 0, count: 4096)
        while true {
            let n = read(fd, &buf, buf.count)
            if n < 0 && errno == EINTR { continue }
            if n <= 0 { break }
            pending.append(buf, count: n)
            while let nl = pending.firstIndex(of: 10) {
                emit(String(decoding: pending[pending.startIndex..<nl], as: UTF8.self))
                pending.removeSubrange(pending.startIndex...nl)
            }
        }
        if !pending.isEmpty { emit(String(decoding: pending, as: UTF8.self)) }
    }
}
