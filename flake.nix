{
  # gtk2 is marked broken from 26.11 onwards
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.05";

  outputs = { nixpkgs, ... }:
    let
      pkgs = nixpkgs.legacyPackages.x86_64-linux;
    in {
      devShells.x86_64-linux.default = pkgs.mkShell {
        # fortify warns on every file at -O0
        hardeningDisable = [ "fortify" ];

        nativeBuildInputs = with pkgs; [
          meson
          ninja
          pkg-config
        ];

        buildInputs = with pkgs; [
          gtk2
          pango
        ];

        packages = with pkgs; [
          # shelled out to at runtime
          curl
          iw
          openssl
          xxd

          # library/ + apis/
          gdk-pixbuf.dev
          netcat-openbsd
          uv

          # mupdf build
          python3
          unzip
        ];
      };

      # separate shell, x86 gtk leaks into pkg-config otherwise
      devShells.x86_64-linux.kindle = pkgs.mkShellNoCC {
        packages = with pkgs; [
          meson
          ninja
          pkg-config-unwrapped

          # mupdf build
          python3
          unzip
        ];
      };
    };
}
