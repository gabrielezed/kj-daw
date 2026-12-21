package pipe

import (
	"context"
	"runtime"
	"sort"
	"time"

	"golang.org/x/sys/windows"
)

const root = "\\\\.\\pipe\\"

func (Local) Endpoints() []string {
	var found windows.Win32finddata
	pattern, _ := windows.UTF16PtrFromString(root + "kj-live-v1-*")
	h, err := windows.FindFirstFile(pattern, &found)
	if err != nil {
		return nil
	}
	defer windows.FindClose(h)
	var names []string
	for {
		name := windows.UTF16ToString(found.FileName[:])
		if PID(name) != 0 {
			names = append(names, name)
		}
		if windows.FindNextFile(h, &found) != nil {
			break
		}
	}
	sort.Strings(names)
	return names
}

func (Local) Exchange(ctx context.Context, endpoint string, body []byte) ([]byte, bool, error) {
	expected := PID(endpoint)
	if expected == 0 {
		return nil, false, ErrUnavailable
	}
	data, err := frame(body)
	if err != nil {
		return nil, false, err
	}
	ctx, cancel := context.WithTimeout(ctx, 10*time.Second)
	defer cancel()
	path, _ := windows.UTF16PtrFromString(root + endpoint)
	const flags = windows.FILE_FLAG_OVERLAPPED | windows.SECURITY_SQOS_PRESENT | windows.SECURITY_IDENTIFICATION
	until := time.Now().Add(2500 * time.Millisecond)
	var h windows.Handle
	for {
		if ctx.Err() != nil {
			return nil, false, ctx.Err()
		}
		h, err = windows.CreateFile(path, windows.GENERIC_READ|windows.GENERIC_WRITE, 0, nil, windows.OPEN_EXISTING, flags, 0)
		if err == nil {
			break
		}
		if err != windows.ERROR_PIPE_BUSY {
			return nil, false, ErrUnavailable
		}
		if time.Now().After(until) {
			return nil, false, ErrBusy
		}
		select {
		case <-ctx.Done():
			return nil, false, ctx.Err()
		case <-time.After(20 * time.Millisecond):
		}
	}
	defer windows.CloseHandle(h)
	var pid uint32
	if windows.GetNamedPipeServerProcessId(h, &pid) != nil || pid != expected {
		return nil, false, ErrUnavailable
	}
	c := connection{ctx: ctx, h: h}
	result, err := exchange(&c, data)
	return result, c.sent, err
}

type connection struct {
	ctx  context.Context
	h    windows.Handle
	sent bool
}

func (c *connection) Read(buf []byte) (int, error) { return c.transfer(buf, false) }

func (c *connection) Write(buf []byte) (int, error) { return c.transfer(buf, true) }

func (c *connection) transfer(buf []byte, write bool) (int, error) {
	event, err := windows.CreateEvent(nil, 1, 0, nil)
	if err != nil {
		return 0, err
	}
	defer windows.CloseHandle(event)
	op := &windows.Overlapped{HEvent: event}
	var n uint32
	if c.ctx.Err() != nil {
		return 0, c.ctx.Err()
	}
	if write {
		c.sent = true
		err = windows.WriteFile(c.h, buf, &n, op)
	} else {
		err = windows.ReadFile(c.h, buf, &n, op)
	}
	if err == windows.ERROR_IO_PENDING {
		// Join cancellation before the handle can be reused. Drain the OVERLAPPED
		// even on cancellation, keeping the kernel's buffer alive until completion.
		done := make(chan struct{})
		stop := context.AfterFunc(c.ctx, func() { windows.CancelIoEx(c.h, op); close(done) })
		err = windows.GetOverlappedResult(c.h, op, &n, true)
		if !stop() {
			<-done
		}
		runtime.KeepAlive(buf)
		if c.ctx.Err() != nil {
			return 0, c.ctx.Err()
		}
	}
	if err == nil && n == 0 {
		return 0, ErrUnavailable
	}
	return int(n), err
}
