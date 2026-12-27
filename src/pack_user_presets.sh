#!/bin/sh
# pack_user_presets.sh <folder> <output.cpp>   Writes presets/*.conf into a C++ file, so the layer needs no files at runtime.
# Those would be out of reach in Flatpak and in Steam's container. Runs on every build, touches the output only on a change.
set -eu
export LC_ALL=C
new=$2.new
{
    echo '// Made by pack_user_presets.sh from the files in presets/'
    echo '#include "user_presets.hpp"'
    echo 'const vkBasalt::PackedPreset vkBasalt::kPackedPresets[] = {'
    for file in "$1"/*.conf; do
        [ -f "$file" ] || continue
        printf '{"%s",\n' "$(basename "$file" .conf | tr -cd 'a-z0-9-')"
        # Plain ASCII only, and as escaped strings, so that no text can end the string and become code
        tr -cd '\n -~' < "$file" | sed 's/[\\"?]/\\&/g; s/.*/"&\\n"/'
        echo '},'
    done
    echo '{nullptr, nullptr}};'
} > "$new"
if cmp -s "$new" "$2"; then rm "$new"; else mv "$new" "$2"; fi
