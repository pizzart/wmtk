Errors
======

The Game Disc could not be read
-------------------------------

``The Game Disc could not be read.``

.. image:: img/The_Game_Disc_could_not_be_read.png
   :width: 800
   
Causes:

* A game file is missing or corrupted. Likely a .DPC file.

Solutions:

* Check the output log for the error message and report it to the mod author.

Save failed!
------------------------------------

``Save failed! Would you like to try again?``

.. image:: img/Save_failed.png
   :width: 800
   
Causes:

* The game failed to write the save state to disk.

Solutions:

* Select ``No`` and hope it works the next time.

3D Objects Don't Render
------------------------------------

.. image:: img/3D_Objects_Dont_Render.png
   :width: 800
   
Causes:

* Graphics Card 3D Settings

Solutions:

* For NVIDIA GPUs, open the ``NVIDIA Control Panel``. Navigate to ``3D Settings -> Manage 3D settings``. Select the ``Program Settings`` tab and select ``FUEL.exe`` as the program to customize. Under ``Specify the settings for this program``, set ``Antialiasing - Mode`` to ``Off``.
* For Intel GPUs, open the ``Intel® Graphics Command Center``. On the ``Home`` page in the ``Games`` tab, click the ``+``/``Add Games`` button to the right of ``My Games``, or ``Manually Select`` if you haven't added any games before, and add ``FUEL.exe``. Once added, click the new ``FUEL`` entry. Under ``DRIVER OVERRIDES``, set ``Anti-Aliasing`` to ``Always Off``.
