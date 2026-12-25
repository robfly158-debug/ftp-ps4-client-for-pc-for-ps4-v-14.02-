// Infinite Warfare zombies cheat menu, PS4 v1.25, all five maps, host only.
//   Open: L2 + R3    Move: L2 / R2    Select: Square    Close: R3
// UFO mode: left stick flies where you look, X goes up, hold Square to go faster.

main()
{
    level thread watch_players();
}

watch_players()
{
    level endon( "game_ended" );

    for (;;)
    {
        if ( isdefined( level.players ) )
        {
            foreach ( player in level.players )
            {
                if ( !isdefined( player.cheat_ready ) && player ishost() )
                {
                    player.cheat_ready = 1;
                    player.cheat_money = 0;
                    player.cheat_ufo = 0;
                    player thread menu_loop();
                }
            }
        }

        wait 1;
    }
}

// ---------------------------------------------------------------- menu

menu_loop()
{
    self endon( "disconnect" );
    level endon( "game_ended" );
    wait 10;
    self iprintlnbold( "Cheats ready: L2 + R3" );

    for (;;)
    {
        if ( can_use_cheats( self ) && self adsbuttonpressed() && self meleebuttonpressed() )
        {
            wait_for_release();
            run_menu();
        }

        wait 0.05;
    }
}

run_menu()
{
    items = build_items();
    lines = [];
    lines[0] = make_line( "IW ZOMBIES CHEATS", 0 );

    for ( i = 0; i < items.size; i++ )
        lines[i + 1] = make_line( items[i].label, i + 1 );

    self allowfire( 0 );
    selected = 0;
    chosen = undefined;
    paint( lines, items, selected );

    while ( can_use_cheats( self ) )
    {
        if ( self meleebuttonpressed() )
            break;

        if ( self usebuttonpressed() )
        {
            chosen = items[selected];
            break;
        }

        if ( self adsbuttonpressed() || self attackbuttonpressed() )
        {
            if ( self adsbuttonpressed() )
                selected--;
            else
                selected++;

            if ( selected < 0 )
                selected = items.size - 1;

            if ( selected >= items.size )
                selected = 0;

            paint( lines, items, selected );
            wait 0.2;
        }

        wait 0.05;
    }

    foreach ( line in lines )
        line destroy();

    wait_for_release();

    if ( !isdefined( self.disabledfire ) || self.disabledfire <= 0 )
        self allowfire( 1 );

    if ( isdefined( chosen ) )
        run_item( chosen );
}

run_item( item )
{
    switch ( item.action )
    {
        case "money":
            toggle_money();
            break;
        case "ufo":
            toggle_ufo();
            break;
        case "pap":
            pap_all_weapons();
            break;
        case "weapon":
            give_wonder_weapon( item.weapon, item.pap_level );
            break;
    }
}

build_items()
{
    items = [];
    items[items.size] = make_item( "Infinite money", "money" );
    items[items.size] = make_item( "UFO mode", "ufo" );
    items[items.size] = make_item( "Pack-a-Punch 2 all weapons", "pap" );

    // Same weapons the game's own Director's Cut adds on each map, so they are always loaded.
    switch ( level.script )
    {
        case "cp_zmb":
            items[items.size] = make_item( "Dischord", "weapon", "iw7_dischord_zm_pap1+dischordpap1+camo20", 2 );
            items[items.size] = make_item( "Face Melter", "weapon", "iw7_facemelter_zm_pap1+fmpap1+camo22", 2 );
            items[items.size] = make_item( "Head Cutter", "weapon", "iw7_headcutter_zm_pap1+hcpap1+camo21", 2 );
            items[items.size] = make_item( "Shredder", "weapon", "iw7_shredder_zm_pap1+shredderpap1+camo23", 2 );
            items[items.size] = make_item( "Forge Freeze", "weapon", "iw7_forgefreeze_zm+forgefreezealtfire", 1 );
            break;
        case "cp_rave":
            items[items.size] = make_item( "Harpoon: Acid Rain", "weapon", "iw7_harpoon1_zm", 1 );
            items[items.size] = make_item( "Harpoon: Ben Franklin", "weapon", "iw7_harpoon2_zm", 1 );
            items[items.size] = make_item( "Harpoon: Trap-o-Matic", "weapon", "iw7_harpoon3_zm+akimbo", 1 );
            items[items.size] = make_item( "Harpoon: Whirlwind", "weapon", "iw7_harpoon4_zm", 1 );
            break;
        case "cp_disco":
            items[items.size] = make_item( "Nunchucks", "weapon", "iw7_nunchucks_zm_pap2+camo222", 3 );
            items[items.size] = make_item( "Katana", "weapon", "iw7_katana_zm_pap2+camo222", 3 );
            break;
        case "cp_town":
            items[items.size] = make_item( "Cutie", "weapon", "iw7_cutie_zm+cutiecrank+cutiegrip+cutieplunger", 3 );
            break;
        case "cp_final":
            items[items.size] = make_item( "Venom-X", "weapon", "iw7_venomx_zm_pap2+camo34", 3 );
            break;
    }

    return items;
}

make_item( label, action, weapon, pap_level )
{
    item = spawnstruct();
    item.label = label;
    item.action = action;
    item.weapon = weapon;
    item.pap_level = pap_level;
    return item;
}

make_line( text, row )
{
    line = newclienthudelem( self );
    line.x = 40;
    line.y = 120 + row * 16;
    line.alignx = "left";
    line.aligny = "top";
    line.horzalign = "left";
    line.vertalign = "top";
    line.font = "default";
    line.fontscale = 1.2;
    line.sort = 1000;
    line.hidewheninmenu = 1;
    line.color = ( 1, 0.8, 0.2 );
    line settext( text );
    return line;
}

// Selected line is yellow, cheats that are on are green, everything else is white.
paint( lines, items, selected )
{
    for ( i = 0; i < items.size; i++ )
    {
        is_on = items[i].action == "money" && self.cheat_money || items[i].action == "ufo" && self.cheat_ufo;

        if ( i == selected )
            lines[i + 1].color = ( 1, 1, 0 );
        else if ( is_on )
            lines[i + 1].color = ( 0.3, 1, 0.3 );
        else
            lines[i + 1].color = ( 1, 1, 1 );
    }
}

wait_for_release()
{
    while ( self adsbuttonpressed() || self meleebuttonpressed() || self usebuttonpressed() || self attackbuttonpressed() )
        wait 0.05;
}

can_use_cheats( player )
{
    if ( !isalive( player ) )
        return 0;

    if ( scripts\engine\utility::is_true( player.inlaststand ) )
        return 0;

    return !scripts\engine\utility::is_true( player.is_fast_traveling );
}

// ---------------------------------------------------------------- money

toggle_money()
{
    self.cheat_money = !self.cheat_money;

    if ( self.cheat_money )
    {
        self thread money_loop();
        self iprintlnbold( "Infinite money ON" );
    }
    else
    {
        self notify( "cheat_money_off" );
        self iprintlnbold( "Infinite money OFF" );
    }
}

money_loop()
{
    self endon( "disconnect" );
    self endon( "cheat_money_off" );
    level endon( "game_ended" );

    for (;;)
    {
        // maxcurrency is the game's own wallet limit for this player.
        if ( isdefined( self.maxcurrency ) && self scripts\cp\cp_persistence::get_player_currency() < self.maxcurrency )
            self scripts\cp\cp_persistence::set_player_currency( self.maxcurrency );

        wait 0.25;
    }
}

// ---------------------------------------------------------------- UFO mode

toggle_ufo()
{
    if ( self.cheat_ufo )
    {
        self.cheat_ufo = 0;
        self iprintlnbold( "UFO mode OFF" );
        return;
    }

    self.cheat_ufo = 1;
    self thread ufo_loop();
    self iprintlnbold( "UFO mode ON" );
}

// The retail game has the engine's noclip and ufo commands removed, so the player rides an invisible object.
ufo_loop()
{
    mover = spawn( "script_origin", self.origin );
    mover thread delete_with_player( self );
    self endon( "disconnect" );
    self playerlinkto( mover );

    while ( self.cheat_ufo && can_use_cheats( self ) )
    {
        stick = self getnormalizedmovement();
        angles = self getplayerangles();
        step = anglestoforward( angles ) * stick[0] + anglestoright( angles ) * stick[1];

        if ( self jumpbuttonpressed() )
            step = step + ( 0, 0, 1 );

        speed = 30;

        if ( self usebuttonpressed() )
            speed = 90;

        if ( length( step ) > 0.1 )
            mover moveto( mover.origin + step * speed, 0.05 );

        wait 0.05;
    }

    self.cheat_ufo = 0;

    // A portal trip links the player to its own object, so leave that link alone.
    if ( !scripts\engine\utility::is_true( self.is_fast_traveling ) )
        self unlink();

    self notify( "cheat_ufo_done" );
}

delete_with_player( player )
{
    player scripts\engine\utility::waittill_any( "disconnect", "cheat_ufo_done" );
    self delete();
}

// ---------------------------------------------------------------- weapons

// Boss fights reward players with these same two calls. pap_max 3 is what Director's Cut sets,
// and it also lets the Pack-a-Punch machine do the second upgrade for the rest of the game.
pap_all_weapons()
{
    level.pap_max = 3;

    if ( !isdefined( level.upgrade_weapons_func ) )
        return;

    level [[ level.upgrade_weapons_func ]]();
    level [[ level.upgrade_weapons_func ]]();
    self iprintlnbold( "Weapons Pack-a-Punched" );
}

give_wonder_weapon( weapon, pap_level )
{
    if ( scripts\engine\utility::is_true( self.kung_fu_mode ) || isdefined( self.paping_weapon ) )
    {
        self iprintlnbold( "Not right now" );
        return;
    }

    self loadweaponsforplayer( [ weapon ], 1 );
    wait 1;

    if ( !can_use_cheats( self ) )
        return;

    name = scripts\cp\utility::getrawbaseweaponname( weapon );

    if ( self scripts\cp\cp_weapon::has_weapon_variation( weapon ) )
    {
        foreach ( owned in self getweaponslistall() )
        {
            if ( scripts\cp\utility::getrawbaseweaponname( owned ) == name )
                self takeweapon( owned );
        }
    }
    else if ( scripts\cp\zombies\zombies_weapons::should_take_players_current_weapon( self ) )
    {
        old = self scripts\cp\utility::getvalidtakeweapon();
        self.pap[scripts\cp\utility::getrawbaseweaponname( old )] = undefined;
        self takeweapon( old );
    }

    weapon = self scripts\cp\utility::_giveweapon( weapon, undefined, undefined, 0 );
    entry = spawnstruct();
    entry.lvl = pap_level;
    self.pap[name] = entry;
    self notify( "weapon_level_changed" );
    self givemaxammo( weapon );
    self switchtoweapon( weapon );
}
