{
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      system = "x86_64-linux";
      pkgs = import nixpkgs {
        inherit system;
        crossSystem = {
          config = "armv7l-unknown-linux-musleabihf";
        };
      };
    in {
      packages.${system}.default = pkgs.pkgsStatic.stdenv.mkDerivation {
        pname = "kindle-app";
        version = "0.1.0";
        src = ./.;
        
         nativeBuildInputs = with pkgs; [
            meson
            ninja
            pkg-config
          ];

          # Runtime/link libraries for the target platform
          buildInputs = with pkgs; [
            # e.g. glib, gtk4, openssl
          ];

      };
    };
}
