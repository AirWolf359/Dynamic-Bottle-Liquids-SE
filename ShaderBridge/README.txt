DBL VR - Open Shaders Receiver for Shader Bridge
================================================

An optional add-on for Dynamic Bottle Liquids SE VR.

With Open Shaders, see-through bottles in DBL VR cast tinted shadows only if
Open Shaders' lighting shader has DBL's receiver code in it. This pack lets
Shader Bridge add that code while the shaders compile, so you don't need to
generate the receiver overlay with the Python tool.

Caustics (the bright light patterns from bottles) work without it.


When you need it
----------------

Install it only if you use all of these:
- Dynamic Bottle Liquids SE VR 1.3.1.2 or later
- Open Shaders (tested with 2.19.0 and 2.29.0)
- Shader Bridge (tested with 0.3.1)

You don't need it with Community Shaders Expanded, ENB or without a shader
framework. Shader Bridge would leave it out there, and installing it would
only make the game recompile its lighting shaders once for nothing.

You don't need it if you already use the receiver overlay made with the
Python tool. Use one or the other; if both are installed, DBL uses the
overlay.


Installing
----------

Install this archive with your mod manager like any mod. The first start
after installing (or updating) it takes longer: Shader Bridge recompiles the
lighting shaders with DBL's code.

To check that it works, open DBL's log after loading a save:
    Documents\My Games\Skyrim VR\SKSE\Dynamic Bottle Liquids SE.log
It should contain a line with:
    Open point-light receiver through Shader Bridge

If it doesn't, ShaderBridge.log in the same folder says why the pack was
left out, for example after an Open Shaders update changed its lighting code.

Update this pack when DBL's release notes say it changed.


Source: https://github.com/AirWolf359/Dynamic-Bottle-Liquids-SE (tag v1.3.1.2), released
under GPL-3.0.
