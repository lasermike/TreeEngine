<!DOCTYPE qgis PUBLIC 'http://mrcc.com/qgis.dtd' 'SYSTEM'>
<!-- The roads file's default QGIS style (QGIS loads <file>.qml beside a layer's file): its kind and surface fields as
     dropdowns of the values the engine takes (Game/RoadNetwork.h), so they can't be mistyped. Forms only; the layer's
     symbology is left to QGIS. Copy it to <Name>.roads.qml for another area. -->
<qgis version="3.34.0" styleCategories="Fields|Forms">
  <fieldConfiguration>
    <field name="kind" configurationFlags="NoFlag">
      <editWidget type="ValueMap">
        <config>
          <Option type="Map">
            <Option type="List" name="map">
              <Option type="Map"><Option type="QString" name="road" value="road"/></Option>
              <Option type="Map"><Option type="QString" name="driveway" value="driveway"/></Option>
              <Option type="Map"><Option type="QString" name="trail" value="trail"/></Option>
              <Option type="Map"><Option type="QString" name="prop (a point)" value="prop"/></Option>
            </Option>
          </Option>
        </config>
      </editWidget>
    </field>
    <field name="surface" configurationFlags="NoFlag">
      <editWidget type="ValueMap">
        <config>
          <Option type="Map">
            <Option type="List" name="map">
              <Option type="Map"><Option type="QString" name="(none: paved roads, dirt trails)" value="{2839923C-8B7D-419E-B84B-CA2FE9B80EC7}"/></Option>
              <Option type="Map"><Option type="QString" name="paved (lane markings on county roads)" value="paved"/></Option>
              <Option type="Map"><Option type="QString" name="paved, no lane markings" value="paved-unmarked"/></Option>
              <Option type="Map"><Option type="QString" name="chip seal" value="chip-seal"/></Option>
              <Option type="Map"><Option type="QString" name="gravel" value="gravel"/></Option>
              <Option type="Map"><Option type="QString" name="gravel with dirt patches" value="gravel-patchy"/></Option>
              <Option type="Map"><Option type="QString" name="large compacted gravel (trailer pads)" value="pad-gravel"/></Option>
              <Option type="Map"><Option type="QString" name="packed dirt with weeds (roads); dirt trail (trails)" value="dirt"/></Option>
              <Option type="Map"><Option type="QString" name="trail: bark chips" value="bark-chip"/></Option>
              <Option type="Map"><Option type="QString" name="trail: grass" value="grass"/></Option>
              <Option type="Map"><Option type="QString" name="trail: overgrown" value="overgrown"/></Option>
            </Option>
          </Option>
        </config>
      </editWidget>
    </field>
  </fieldConfiguration>
</qgis>
