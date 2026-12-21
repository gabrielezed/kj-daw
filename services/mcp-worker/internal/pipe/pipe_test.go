package pipe

import (
	"bytes"
	"encoding/binary"
	"testing"
)

type duplex struct {
	*bytes.Reader
	out bytes.Buffer
}

func (d *duplex) Write(data []byte) (int, error) { return d.out.Write(data[:1]) }

func TestFraming(t *testing.T) {
	for _, invalid := range [][]byte{nil, {0}, {0xff}, make([]byte, MaxRequest+1)} {
		if _, err := frame(invalid); err == nil {
			t.Fatal("accepted malformed request")
		}
	}
	request, err := frame(bytes.Repeat([]byte("x"), MaxRequest))
	if err != nil || binary.LittleEndian.Uint32(request) != MaxRequest {
		t.Fatal("request boundary")
	}
	for _, size := range []uint32{0, MaxResponse + 1, 12} {
		d := &duplex{Reader: bytes.NewReader(binary.LittleEndian.AppendUint32(nil, size))}
		if _, err := exchange(d, request[:4]); err == nil {
			t.Fatal("accepted bad response")
		}
	}
	body := bytes.Repeat([]byte("y"), MaxResponse)
	d := &duplex{Reader: bytes.NewReader(append(binary.LittleEndian.AppendUint32(nil, MaxResponse), body...))}
	got, err := exchange(d, request)
	if err != nil || !bytes.Equal(body, got) || !bytes.Equal(d.out.Bytes(), append(request, 0)) {
		t.Fatal("framing or acknowledgement")
	}
}

func TestLocalOnly(t *testing.T) {
	if PID("kj-live-v1-123") != 123 {
		t.Fatal("PID")
	}
	for _, v := range []string{"kj-live-v1-0", "kj-live-v1-012", "kj-live-v1-4294967296", "kj-live-v1-2/other", "//peer/pipe/kj-live-v1-1"} {
		if PID(v) != 0 {
			t.Fatal(v)
		}
	}
}
