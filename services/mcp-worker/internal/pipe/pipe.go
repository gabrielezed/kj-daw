// Package pipe carries a single live request per local connection.
package pipe

import (
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"io"
	"strconv"
	"strings"
	"unicode/utf8"
)

const MaxRequest = 136 * 1024 // Of a script. The live client holds every other request to less.
const MaxResponse = 2 * 1024 * 1024

var ErrFrame = errors.New("invalid live frame")
var ErrBusy = errors.New("pipe busy")
var ErrUnavailable = errors.New("local pipe unavailable")

type Transport interface {
	Endpoints() []string
	// sent is true if the peer may have received the request, even on cancellation.
	Exchange(context.Context, string, []byte) (response []byte, sent bool, err error)
}
type Local struct{}

func PID(endpoint string) uint32 {
	suffix, ok := strings.CutPrefix(endpoint, "kj-live-v1-")
	n, err := strconv.ParseUint(suffix, 10, 32)
	if !ok || err != nil || n == 0 || suffix[0] == '0' {
		return 0
	}
	return uint32(n)
}

func frame(body []byte) ([]byte, error) {
	if len(body) == 0 || len(body) > MaxRequest || !utf8.Valid(body) || bytes.IndexByte(body, 0) >= 0 {
		return nil, ErrFrame
	}
	return append(binary.LittleEndian.AppendUint32(nil, uint32(len(body))), body...), nil
}

func exchange(rw io.ReadWriter, data []byte) ([]byte, error) {
	for len(data) > 0 {
		n, err := rw.Write(data)
		if err != nil {
			return nil, err
		}
		if n == 0 {
			return nil, io.ErrShortWrite
		}
		data = data[n:]
	}
	var size uint32
	if err := binary.Read(rw, binary.LittleEndian, &size); err != nil {
		return nil, err
	}
	if size == 0 || size > MaxResponse {
		return nil, ErrFrame
	}
	response := make([]byte, size)
	if _, err := io.ReadFull(rw, response); err != nil {
		return nil, err
	}
	_, _ = rw.Write([]byte{0}) // Close also acknowledges a complete response.
	if !utf8.Valid(response) {
		return nil, ErrFrame
	}
	return response, nil
}
