package tools

import (
	"context"
	"fmt"
	"slices"
	"sync"
	"time"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
)

const (
	queueCapacity = 32
	queuePatience = 30 * time.Second
)

// queue lets one call at a time reach KJ and keeps the others in the order they arrived. The connection carries a
// single request, and each call sees the outcome of the one before it, such as a write that became uncertain.
type queue struct {
	mu      sync.Mutex
	held    bool
	waiting []chan struct{}
	leave   chan struct{} // Closed when a disconnect waits for the call that holds the turn.
}

// enter waits for a turn. A disconnect goes before the others, is never turned away for lack of room and asks the
// running call to stop waiting for the musician or for KJ.
func (q *queue) enter(ctx context.Context, disconnect bool, patience time.Duration) live.Error {
	q.mu.Lock()
	if !q.held {
		q.held, q.leave = true, make(chan struct{})
		q.mu.Unlock()
		return nil
	}
	if !disconnect && len(q.waiting) >= queueCapacity {
		q.mu.Unlock()
		return crowded(fmt.Sprintf("%d calls already wait for KJ, at most %d can", queueCapacity, queueCapacity))
	}
	turn := make(chan struct{})
	if disconnect {
		q.waiting = slices.Insert(q.waiting, 0, turn)
		select {
		case <-q.leave:
		default:
			close(q.leave)
		}
	} else {
		q.waiting = append(q.waiting, turn)
	}
	q.mu.Unlock()

	timer := time.NewTimer(patience)
	defer timer.Stop()
	var e live.Error
	select {
	case <-turn:
		return nil
	case <-ctx.Done():
		e = live.Fail("timeout")
	case <-timer.C:
		e = crowded(fmt.Sprintf("the call before this one is still running after %d seconds and may wait for the musician", int(patience.Seconds())))
	}
	q.mu.Lock()
	at := slices.Index(q.waiting, turn)
	if at >= 0 {
		q.waiting = slices.Delete(q.waiting, at, at+1)
	}
	q.mu.Unlock()
	if at < 0 { // The turn came at the same moment. Pass it on.
		q.exit()
	}
	return e
}

func (q *queue) exit() {
	q.mu.Lock()
	defer q.mu.Unlock()
	if len(q.waiting) == 0 {
		q.held = false
		return
	}
	q.leave = make(chan struct{})
	close(q.waiting[0])
	q.waiting = q.waiting[1:]
}

func crowded(reason string) live.Error {
	return live.Error{"code": "busy", "message": "Too many requests at once: " + reason + ". Nothing was sent. Send this call again when the others have answered.",
		"details": obj{"maximumWaiting": queueCapacity, "retryAfterSeconds": 1}}
}

type leaveKey struct{}

// running gives the call that holds the turn the signal to stop waiting.
func (q *queue) running(ctx context.Context) context.Context {
	q.mu.Lock()
	defer q.mu.Unlock()
	return context.WithValue(ctx, leaveKey{}, q.leave)
}

// leaving is closed when a disconnect waits for this call. A loop that asks KJ again and again stops there, between
// two requests, so that a request already sent always gets its answer.
func leaving(ctx context.Context) <-chan struct{} {
	leave, _ := ctx.Value(leaveKey{}).(chan struct{})
	return leave
}
