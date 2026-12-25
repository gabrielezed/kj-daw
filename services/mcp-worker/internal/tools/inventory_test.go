package tools

import (
	"fmt"
	"os"
	"regexp"
	"slices"
	"strings"
	"testing"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
	"github.com/modelcontextprotocol/go-sdk/mcp"
)

// The worker names its version in errors and in the MCP handshake, so it has to be the version of the build.
func TestProductVersion(t *testing.T) {
	source, err := os.ReadFile("../../../../CMakeLists.txt")
	if err != nil {
		t.Fatal(err)
	}
	number := regexp.MustCompile(`project\([^)]*VERSION ([0-9.]+)`).FindSubmatch(source)
	label := regexp.MustCompile(`KJ_PRODUCT_VERSION "\$\{PROJECT_VERSION\}([^"]*)"`).FindSubmatch(source)
	if number == nil || label == nil || string(number[1])+string(label[1]) != live.Product {
		t.Fatalf("live.Product is %s, not the version in CMakeLists.txt", live.Product)
	}
}

// Generate the documentation inventory with the same grouping and aliases as
// the worker. Windows conformance compares the SDK list after real approval.
// Only routing metadata is needed here, never a project, device or grant.
func TestDesktopInventory(t *testing.T) {
	source, err := os.ReadFile("../../../../modules/ui/core/LiveMethods.hpp")
	if err != nil {
		t.Fatal(err)
	}
	_, table, ok := strings.Cut(string(source), "} methods[] = {")
	if !ok {
		t.Fatal("missing desktop methods")
	}
	table, _, ok = strings.Cut(strings.ReplaceAll(table, "\r", ""), "\n};")
	if !ok {
		t.Fatal("unterminated desktop methods")
	}
	row := regexp.MustCompile(`^\{"([^"]+)", "([^"]+)", "(?:\\.|[^"\\])*"(?:, "([^"]+)")?\},?$`)
	c := catalog{methods: map[string]obj{}, profiles: map[string]obj{}}
	selectors := map[string]string{}
	for line := range strings.SplitSeq(table, "\n") {
		line = strings.TrimSpace(line)
		if line == "" || strings.HasPrefix(line, "//") {
			continue
		}
		match := row.FindStringSubmatch(line)
		if match == nil {
			t.Fatalf("unrecognized method %s", line)
		}
		name, permission, kind := match[1], match[2], match[3]
		if c.methods[name] != nil {
			t.Fatalf("duplicate method %s", name)
		}
		method := obj{"name": name, "permission": permission}
		if kind != "" {
			if prior := selectors[kind]; prior != "" {
				t.Fatalf("query %s shadows %s", name, prior)
			}
			selectors[kind] = name
			method["queryKind"] = kind
		}
		if permission == "transport.control" {
			method["sequence"] = "runtime"
		}
		if strings.HasPrefix(name, "api.discover") {
			c.profiles[strings.TrimPrefix(strings.TrimPrefix(name, "api.discover"), "-")] = obj{}
		}
		if strings.HasPrefix(name, "session.") && !slices.Contains([]string{
			"session.hello", "session.request", "session.request-scopes", "session.permissions", "session.describe", "session.disconnect",
		}, name) {
			t.Fatalf("missing bootstrap route for %s", name)
		}
		c.methods[name] = method
	}
	w := worker{server: mcp.NewServer(&mcp.Implementation{Name: "inventory", Version: "1"}, nil)}
	w.sessions()
	defs := c.definitions()
	for _, name := range []string{"transport.restart-effect", "transport.restart-instrument"} {
		if action := c.methods[name]; action["sequence"] != "runtime" || defs["kj_transport_control"] == nil {
			t.Fatalf("missing generation-checked runtime route %s", name)
		}
	}
	shipped, e := shippedTools()
	if e != nil || len(shipped) != len(defs) {
		t.Fatalf("shipped.json is stale: %d tools instead of %d. Run KJ --write-live-tools (ADR-071)", len(shipped), len(defs))
	}
	for name, tool := range shipped {
		if defs[name] == nil || len(tool.permissions) == 0 {
			t.Fatalf("shipped.json is stale: %s. Run KJ --write-live-tools (ADR-071)", name)
		}
	}
	if len(selectors) == 0 || defs["kj_query"] == nil || defs["kj_discover_operations"] == nil {
		t.Fatal("missing discovery or query routes")
	}
	names := slices.Clone(w.bootstrap)
	for name, d := range defs {
		if d.run == nil || slices.Contains(names, name) {
			t.Fatalf("missing or duplicate handler for %s", name)
		}
		names = append(names, name)
	}
	slices.Sort(names)
	fmt.Println("KJ_MCP_TOOLS", strings.Join(names, " "))
}
