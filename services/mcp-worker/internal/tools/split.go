package tools

import (
	"encoding/json"
	"fmt"
	"regexp"
	"strconv"
	"strings"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
)

// source is the caller's operation behind one record of a batch.
type source struct {
	index int
	name  string
	first int // The position of the record's first item in the caller's list.
}

const defaultRecordBytes = 1024

func (c *catalog) recordBytes() int {
	if n, ok := c.profiles[""]["maxRecordBytes"].(json.Number); ok {
		if limit, err := n.Int64(); err == nil && limit > 0 && limit < defaultRecordBytes {
			return int(limit)
		}
	}
	return defaultRecordBytes
}

// continuation is the operation that carries on a note list its first command could not hold: adding continues
// itself, and replacing continues by adding to what it has just replaced. It is empty when there is none.
func (c *catalog) continuation(name string) string {
	next := name
	if stem, ok := strings.CutSuffix(name, ".replace-notes"); ok {
		next = stem + ".add-notes"
	}
	if !strings.HasSuffix(next, ".add-notes") || c.commands[next] == nil {
		return ""
	}
	return next
}

// fit returns the records for one operation, and the position in the caller's list of each record's first item. A note list that does not fit one record becomes several (#157). Any
// other record that is too long is refused with its size and, for a list, how many items fit.
func (c *catalog) fit(index int, alias string, op obj, parts []string) ([]string, []int, live.Error) {
	name, limit := get(op, "name"), c.recordBytes()
	write := func(name string, parts []string) string {
		record := strings.Join(append([]string{name}, parts...), " ")
		if alias != "" {
			record = alias + " = " + record
		}
		return record
	}
	record := write(name, parts)
	allowed := fmt.Sprintf("at most %d bytes", limit)

	// Find the longest list, the only field whose length the caller can divide.
	at, separator, most := -1, "", 0
	for i, raw := range list(op["fields"]) {
		f := dict(raw)
		kind := get(f, "type")
		isList := kind == "noteList" || kind == "automationPoints" || kind == "csv" || kind == "ids" || kind == "keys" || strings.HasSuffix(kind, "Ids")
		if !isList || at >= 0 && len(parts[i]) <= len(parts[at]) {
			continue
		}
		at, separator, most = i, ",", 0
		if kind == "noteList" {
			separator = ";"
		}
		if n, ok := f["maxItems"].(json.Number); ok {
			bound, _ := n.Int64()
			most = int(bound)
		}
	}
	var items []string
	if at >= 0 {
		items = strings.Split(parts[at], separator)
	}
	if len(record) <= limit && (most == 0 || len(items) <= most) {
		return []string{record}, []int{0}, nil
	}

	// take returns the record with as many leading items as fit, and their number.
	take := func(name string, items []string) (string, int) {
		size := len(write(name, parts)) - len(parts[at])
		count := 0
		for count < len(items) && (most == 0 || count < most) {
			more := len(items[count])
			if count > 0 {
				more += len(separator)
			}
			if size+more > limit {
				break
			}
			size += more
			count++
		}
		chunk := append([]string{}, parts...)
		chunk[at] = strings.Join(items[:count], separator)
		return write(name, chunk), count
	}
	if at < 0 {
		return nil, nil, argError("limit", &index, name, "", fmt.Sprintf("%d bytes", len(record)),
			allowed, "the operation is too long for one command")
	}
	if most > 0 {
		allowed += fmt.Sprintf(" and %d items", most)
	}
	field := get(dict(list(op["fields"])[at]), "name")
	next := ""
	if separator == ";" {
		next = c.continuation(name)
	}
	if next == "" || alias != "" {
		_, count := take(name, items)
		reason := fmt.Sprintf("the operation is too long for one command: the first %d of %d items in %q fit", count, len(items), field)
		if next != "" {
			reason += `, and a list is split only when the operation has no "as" name`
		}
		e := argError("limit", &index, name, field, fmt.Sprintf("%d bytes with %d items", len(record), len(items)),
			allowed, reason)
		details := dict(e["details"])
		details["bytes"], details["maxBytes"], details["items"], details["itemsThatFit"] = len(record), limit, len(items), count
		return nil, nil, e
	}
	records, firsts, sent := []string{}, []int{}, 0
	for command := name; len(items) > 0; command = next {
		chunk, count := take(command, items)
		if count == 0 {
			return nil, nil, argError("limit", &index, name, field, "", allowed, "one item does not fit a command")
		}
		records, firsts, items = append(records, chunk), append(firsts, sent), items[count:]
		sent += count
	}
	return records, firsts, nil
}

// The desktop counts the notes of one record.
var notePosition = regexp.MustCompile(`\bNote at index ([0-9]+)`)

var commandPrefix = regexp.MustCompile(`^command ([0-9]+)( \([^)]*\))?`)

// atSource points a desktop error at the operation the caller sent, since splitting moves later commands.
func atSource(e live.Error, sources []source) live.Error {
	if e == nil || len(sources) == 0 {
		return e
	}
	find := func(text string) (source, bool) {
		i, err := strconv.Atoi(text)
		if err != nil || i < 0 || i >= len(sources) {
			return source{}, false
		}
		return sources[i], true
	}
	message := get(obj(e), "message")
	if match := commandPrefix.FindStringSubmatch(message); match != nil {
		if from, ok := find(match[1]); ok {
			prefix := "command " + strconv.Itoa(from.index)
			if match[2] != "" {
				prefix += " (" + from.name + ")"
			}
			e["message"] = prefix + notePosition.ReplaceAllStringFunc(message[len(match[0]):], func(text string) string {
				n, err := strconv.Atoi(notePosition.FindStringSubmatch(text)[1])
				if err != nil {
					return text
				}
				return "Note at index " + strconv.Itoa(from.first+n)
			})
		}
	}
	details := dict(e["details"])
	if n, ok := details["command"].(json.Number); ok {
		if from, ok := find(n.String()); ok {
			details["command"] = from.index
			if details["operation"] != nil {
				details["operation"] = from.name
			}
		}
	}
	return e
}
