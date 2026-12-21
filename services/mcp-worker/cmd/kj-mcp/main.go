package main

import (
	"context"
	"fmt"
	"os"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/pipe"
	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/tools"
)

func main() {
	if tools.Run(context.Background(), pipe.Local{}) != nil {
		fmt.Fprintln(os.Stderr, "KJ MCP stdio session ended with an error")
		os.Exit(1)
	}
}
