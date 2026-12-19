# Sourced by build.sh, test.sh and ccache-master.sh: Homebrew's tools on PATH on macOS.
#
# A non-interactive ssh shell on macOS starts with PATH=/usr/bin:/bin:/usr/sbin:/sbin: no Homebrew, so no cmake, ninja
# or ccache ("cmake: command not found"). The Homebrew bin folders that exist and are missing go at the end of PATH:
# a tool already on it keeps its precedence. Elsewhere nothing changes.
if [ "$(uname -s 2>/dev/null)" = Darwin ]; then
  for UNREAL_BREW_BIN in /opt/homebrew/bin /usr/local/bin; do
    [ -d "$UNREAL_BREW_BIN" ] || continue
    case ":$PATH:" in
      *":$UNREAL_BREW_BIN:"*) ;;
      *) PATH="$PATH:$UNREAL_BREW_BIN" ;;
    esac
  done
  unset UNREAL_BREW_BIN
  export PATH
fi
