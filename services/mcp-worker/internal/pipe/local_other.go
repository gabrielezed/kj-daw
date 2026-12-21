//go:build !windows

package pipe

import "context"

func (Local) Endpoints() []string { return nil }

func (Local) Exchange(context.Context, string, []byte) ([]byte, bool, error) {
	return nil, false, ErrUnavailable
}
